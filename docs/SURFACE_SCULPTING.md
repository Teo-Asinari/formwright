# Surface sculpting with dynamic topology

`SurfaceSculptSession` sculpts a triangle mesh directly. Brushes move its
vertices, and dynamic topology adds and removes triangles under the brush, so
detail follows the brush rather than a fixed resolution. It is the counterpart
of the voxel sculpt (`docs/VOXEL_SCULPTING.md`): the two convert into each
other, and the brushes share the voxel brushes' strength, falloff, spacing and
pressure model, so a stroke at the same settings moves the surface the same
distance in either. Written from scratch; nothing here comes from Blender.

## The mesh

`SurfaceMesh` is a corner table: corner *c* belongs to triangle *c* / 3, names
one vertex, and knows the corner facing it across the opposite edge. Split,
collapse and flip are a handful of index writes, and every write goes through a
recorder that keeps the state it overwrote.

`from_mesh` welds vertices at identical positions -- extraction and importers
repeat a shared position bit for bit wherever normals or UVs split a vertex --
drops degenerate and duplicate triangles, and repairs the rest into a manifold:
an edge not used exactly once in each direction is cut open, and a vertex whose
triangles form several fans becomes one vertex per fan. `quality()` reports the
invariants the tests hold it to: manifold edges and vertices, no degenerate or
folded triangles (facing against the triangles across their edges), and the
smallest angle.

Triangles are grouped into spatial leaves of up to 4096. A leaf is both the
unit of the spatial tree -- raycasts and brush queries visit only the leaves
whose boxes they touch, through a small tree over the leaf boxes -- and the
unit of GPU upload: an edit marks the leaves it touched, and
`take_chunk_changes` rebuilds and reports only those. A leaf that fills past
4096 splits at its median; one that empties is reported gone.

## Dynamic topology

Each dab refines inside its sphere before it moves anything:

- **Split** every edge longer than the detail length *L*, longest first.
- **Collapse** every edge shorter than 0.4 *L*, shortest first, to its midpoint
  -- only where the link condition holds (the two ends share exactly the two
  vertices across the edge), no new triangle turns over, falls under the sliver
  floor or folds against its neighbours, and no new edge exceeds *L*.
- **Flip** edges among the triangles it made where that improves the worse of
  the two triangles' smallest angles, and **relax** the vertices it placed
  along the surface -- one at a time, each move checked against the surface as
  it is by then.
- **Repair slivers** anywhere in the brush: flip a cap's long edge, collapse a
  needle's short one (accepting a result no worse than what is already there),
  or relax its corners in place.

Detail is **relative** -- *L* is a fraction of the brush's radius, 0.5 by
default, so a big brush works coarse and a small one fine -- or **constant** in
world units, **screen** in pixels at the stroke depth, or **off**. Screen
detail refines as you zoom in. It never goes below a hundredth of the radius.
Work is bounded: each refinement pass allows at most 600 splits and, separately, 600 collapses
(`kSurfaceTopologyBudget`), taken in a total order of length then vertex ids.
A surface far denser or coarser than its detail converges over later dabs, and
the result does not depend on the thread count.

After a placed dab moves the surface, a separate tidy pass gets one quarter
of the refinement budget plus one operation. It repairs slivers a quarter
radius past the brush as well as inside it.

**No triangle is ever turned over, folded or thinned into a sliver** (under
12°, `kSurfaceMinAngleDeg`). Topology operations check it before they act, on
the configuration they would leave. Brush moves are guarded the same way: a
vertex whose move would turn a triangle over, thin one past the floor (or a
sliver further), or fold one against its neighbours has the move halved -- up
to four times -- then dropped, round after round until nothing is flagged; each
round reads the previous round's scales, so the result is deterministic.
Measured by `surface.dynamic_topology`: every brush, forward and inverted,
three strong passes each (strength 0.8), then snake hook pulling three limbs, a
grab and more strokes over them -- 180,000 triangles, smallest angle 12.1°, no
folds, no slivers, still a closed manifold.

## Brushes

| brush | one default stroke, peak / radius | reticle predicts |
| --- | --- | --- |
| draw | +0.147 | +0.150 |
| clay | +0.146 | +0.150 |
| clay strips | +0.147, square footprint 1.6× draw's width | +0.150 |
| inflate | +0.147 | +0.150 |
| crease | −0.090, narrow | −0.092 |
| smooth, flatten | −0.075, −0.077 on a ridge 0.44 radii high | 0 |

Measured on a flat sheet with detail on (`dcc_surface_tuning`, pinned by
`surface.brush_tuning`). One stroke's height does not depend on spacing (within
10% from 0.2 to 0.5; spacing reaches 3 radii, where an alpha's prints stand
apart and each dab carries the whole pass at its centre) or mesh density (4 to
16 edges per radius), halves at half
pressure, follows the pressure curve, and pressure can size the brush.

- **Draw** moves along the brush's area normal; **inflate** along each vertex's
  own normal.
- **Draw Sharp** concentrates Draw into a sharp falloff and pinches inward;
  **Pinch** is the standalone tangential contraction brush.
- **Clay** fills toward a plane a step above the surface under the brush:
  hollows rise, what stands above the plane stays, so clay builds flat-topped.
  **Clay strips** does the same with a square footprint aligned to the stroke,
  fitted to the surface at every dab.
- **Crease** cuts a narrow groove and pinches toward the stroke's line.
- **Scrape** lowers only material above the sampled plane; **Fill** raises only
  hollows below it. **Plateau** approaches one plane captured at the
  beginning of the stroke, so later dabs cannot keep raising its cap.
- **Layer** raises each vertex along its own normal, as the stroke first
  found it, to the falloff's share of `radius * strength` and no further:
  an even skin that follows a curved form, however often the stroke passes.
  Strength sets the height, not how fast it gets there.
- **Mud** (`Alt+J`, any brush) scales each vertex's step by
  `dcc::sculpt_noise_weight`: three octaves of value noise sampled where the
  vertex stood when the stroke began, so passes agree, with lumps
  `noise_scale` radii across (`Alt+Shift+J`). Brushes that build toward a
  height -- Clay, Clay Strips, Plateau, Clay Thumb, and Layer through its
  falloff -- have that height scaled too; otherwise they would only arrive
  more slowly and repeated passes would even the lumps out. Sessions record
  it. Surface only.
- **Clay Thumb** fills like Clay toward a plane that tilts up ahead of the
  stroke, from about 10 degrees to 45 as it travels, and presses gently
  down behind its centre: the build thickens along the stroke and banks up
  where it ends.
- **Smooth** relaxes toward each vertex's ring; **flatten** toward the brush's
  plane.
- **Grab** carries what was under the brush when the stroke began with the
  pointer: the centre by the full offset (0.494 for a 0.5 pull), nothing past
  the radius. No topology while the grip is held -- a collapse would retire
  vertices it is carrying. The first dab refines the grip's region before
  capturing those vertices, respecting detail, hidden geometry and topology
  auto-mask restrictions; this refinement belongs to the same undo record.
- **Elastic Grab** (previously labelled Elastic Deform) uses a regularized
  Kelvinlet pull extending over four brush radii. It is available in the **B**
  palette, Tool panel and command search, all from one shared brush list.
- **Snake hook** drags the surface at its tip along with the pointer, refining
  as it goes, so a pull draws out a limb with triangles along it: the tip
  reaches 1.97 of a 2.0 pull, the limb's longest edge 0.082 against a detail of
  0.075.
- **Mask** paints a per-vertex mask every other brush respects: a fully masked
  surface does not move at all. `invert_mask` and `clear_mask` are each one
  undo record; Mask Smooth diffuses a hard edge as another undoable edit.
- **Subdivide** and **Collapse** run topology alone without moving the surface.
  `Shift+Q` independently selects the refinement policy used by other brushes.

**Subtract inverts** (`SurfaceBrush::invert`): draw carves, clay digs, clay strips
dig, inflate deflates, crease raises a ridge, flatten pushes away from its
plane, smooth sharpens, the mask brush erases. Each inverted stroke measures as
the exact mirror of the forward one. Add and subtract is a switch: a **Ctrl**
tap (pressed and released alone), **V**, or the panel pill flips it, and it
stays until flipped again -- the same switch the voxel brushes carry. Sharpening is band-limited -- each
vertex's push is averaged over its ring, so noise one edge across cancels
instead of amplifying -- and no vertex strays more than half a draw stroke from
where the stroke found it; unlimited, the opposite of smoothing turns a surface
into spikes within a few passes. X/Y/Z symmetry mirrors every dab, grab, and
snake hook and composes to all enabled mirror combinations.

## Undo and the journal

A stroke's record holds only what it changed: the first state and the last
state of every triangle and vertex it touched, topology included. Undo writes
the first half back, redo the second; nothing is re-run. Measured by
`surface.session` on 327,680 triangles: a 10-event stroke records 50 KB, a
20-event one 91 KB, against 23 MB for the mesh. Undo and redo restore the exact
state -- every vertex's bits and every triangle -- through splits and
collapses.

With a journal, every record is appended as it is made -- length-prefixed and
checksummed -- and undo and redo are appended as markers. `recover(base, path)`
replays every complete record onto the mesh the journal began from and cuts off
a torn tail, so later records append cleanly; a journal written for another
mesh is refused. `stroke_point` raycasts the surface as the stroke found it, so
dabs cannot climb the clay the stroke itself is laying down.

## Performance

The hot phases run on the sculpt thread pool; reductions are summed in fixed
blocks and topology is applied in a total order, so a result is bit-identical
at any thread count (`surface.session` compares 1 and 16). Measured by
`surface.frame_budget` on an icosphere of 1.31 million triangles with the brush
a quarter of the view (the sphere framed to fill the view's height). The test
times each dab and its CPU chunk rebuild; it does not time GPU upload. On 16
threads, Release builds of the same sources:

| brush | GCC 11, Linux: median / worst | MSVC 17.14, Windows: median / worst |
| --- | --- | --- |
| draw | 10.3 ms / 17.9 ms | 13.3 ms / 19.7 ms |
| clay strips | 12.0 ms / 21.4 ms | 15.6 ms / 22.3 ms |
| smooth | 10.5 ms / 14.3 ms | 12.0 ms / 17.2 ms |

The test's goal is a 16.7 ms median on both; it fails only at 20 ms, so a
couple of milliseconds of machine noise does not fail a release build.
Individual dabs still
exceed it -- the first dab of a stroke, and clay strips' last, whose square
reaches furthest into untouched surface. This is the hard case on purpose: the
sphere is far denser than the brush's detail, so every dab spends its whole
collapse budget. Profiled, a dab's time goes to collapsing (about a quarter),
the move guard, normal and leaf-box upkeep, and relaxing and flipping what the
collapses left, in roughly equal parts. The guard computes each affected
triangle's normal once per round, the leaves' boxes are refitted rather than
rebuilt unless a leaf was made or emptied, and moved vertices are recorded in
parallel. `dcc_surface_bench` prints timings across mesh sizes and radii.

## Voxels and surfaces

`SurfaceSculptSession::from_mesh(voxel_session.mesh())` turns a voxel sculpt
into a surface -- surface nets meshes are welded and repaired like any input --
and `SparseVoxelVolume::voxelize(surface.mesh(), voxel)` turns it back.
Measured on a sphere 60 voxels across: the surface encloses the voxel mesh's
volume to one part in ten thousand. The test also checks that revoxelizing a
sculpted surface keeps its volume within 2%.

## In the viewport

In sculpt mode, **D** converts whatever is on screen between voxels and
surface. In surface mode the palette (**B**) holds the brush catalog;
**1**–**8** select the first eight. A **Ctrl** tap switches add and subtract.
Grab and Snake Hook follow the pointer on the plane through where the stroke
began. **Q** cycles relative / constant / screen / off detail. **Shift+,** and
**Shift+.** make detail finer and coarser. Click **x Radius**, **Edge length**,
or **Pixels** in the Tool panel to type a value; Enter applies and Escape
cancels. Relative detail accepts 0.01–1.0 (default 0.5), and screen detail
accepts 2–100 pixels (default 12). **W** inverts the mask and **Shift+W**
clears it. **Shift+M** arms a through-object mask gesture and, pressed again, steps it
through box, lasso, line and polyline (Ctrl at the start erases; a line masks
the side to the left of the direction drawn; a polyline is clicked corner by
corner and closes on its first corner or Enter), and
**H** hides the face set under the pointer (**Shift+H** shows only it,
**Ctrl+H** inverts, **Alt+H** shows all), and gestures armed with **Shift+M**
hide or make face sets as well as mask (**M** steps the action). Hiding is per
triangle: hidden triangles are left out of the chunks the viewport draws and
out of raycasts, a vertex all of whose triangles are hidden is left out of
every brush and filter, and dynamic topology pauses wherever a dab reaches
the edge of a hidden region. Face sets are a per-triangle id that splits
inherit and flips never cross, so a set keeps its outline through dynamic
topology; the Face Sets brush paints a new one each stroke (inverted, it grows
the set under it), **K** masks a set, and the journal packs both into the
triangle record's flag word, so earlier journals read unchanged. Committing
the sculpt keeps both on the object's draw (`SurfaceSculptSession::regions`,
`PreviewDraw::face_sets` and `hidden`), projects save them from format 20 and
`.andmesh` from ANDCCM13, and the next session starts with them.
**O** adds radial symmetry -- 2 to 16 turns of every dab about the axis
**Shift+O** picks, each also mirrored on the enabled axes --
**Alt+X/Y/Z** symmetrizes the surface across a plane (`symmetrized_mesh`
cuts the triangles that cross it, snaps points within a hair onto it, and
mirrors the kept half so both share the seam), **Shift+F** arms a whole-mesh filter -- smooth, inflate, scale, sphere,
random, relax or sharpen, each held back by the mask -- whose amount a
sideways drag sets live (`SurfaceSculptSession::begin_filter`), and
**Shift+C** cycles auto-masks: the connected component under the first dab
(dynamic topology pauses while it is active), cavity and its inverse,
boundary, view normal, and occlusion. Cavity reads the curvature across each
vertex's ring in units of the brush radius, so a hollow reads the same at any
detail; view normal fades a vertex as it turns edge-on to the view; occlusion
casts a ray from each vertex toward the viewer and spares any that hit the
surface on the way. Masked clay shades
darker.

**P** marks a Pose region; **G/R/S** move, rotate and scale it rigidly, and
three transforms bend it instead, along its own length -- from its base,
the mean of the marked vertices that touch unmarked ones, through its
weighted centroid to the farthest tip (a marking with no such edge, or a
band whose centroid sits on it, runs along its longest extent). **Shift+R**
bends that length into an arc toward the drag, or toward an axis after
**X/Y/Z**; **T** twists each cross-section about it, from none at the base
to the full angle at the tip; **Shift+T** warps it, scaling each
cross-section from 1 at the base to a factor at the tip. Nothing behind the
base moves, the pose weights fade the result as they do for the rigid
transforms, and the line drawn from base to tip shows the length used
(`SurfaceSculptSession::update_pose_bend` and its siblings). Leaving sculpt mode commits the surface to the
object, as the voxel sculpt does.

Clay Strips refines its full square footprint and repairs a margin beyond it.
Each dab's displacement is limited by strength and spacing, including subtraction
on curved forms where the fitted plane can lie well below a local peak. This
prevents a single dab snapping the peak down to that plane.

## Limits

Stamps and tubes are voxel tools. Detail below a hundredth of the brush radius
is clamped. Grab does not refine while it holds its grip, so a long pull can
leave long triangles until the next brush passes over them. Self-intersection
-- two parts of the surface passing through each other -- is not prevented;
folds, which are local, are. Splits check the actual float-rounded halves and
adjacent triangles before mutation too: even a mathematical midpoint can change
a face normal enough to fold a triangle on a very tight crease.
