# Voxel-first workflow: remaining steps

Goal (user direction, 2026-11-19): sculpt and paint entirely in voxels, with
colour and material feedback while building, and never mark UV seams to paint
after sculpting. UVs become an automatic export step, not part of the main
loop. Hand UVs stay possible wherever atlas efficiency matters.

## Already in place

- **Volumetric voxel paint:** colour, roughness, metallic, emission and
  subsurface per voxel. It shows live in the viewport and both path tracers
  and is revealed by carving. With **Sculpt with this material**, new clay
  carries a material.
- **Custom surface relief:** height detail finer than the voxels, from brush
  images and procedural patterns, with no UVs. It survives remeshing,
  transforms, commit, save and reopen, and bakes into normal maps. See
  [brush images](BRUSH_IMAGES.md).
- **Patterns and library:** voxel Paint **Pattern** paints any procedural
  library material triplanar: colours into the voxels, height as relief.
  The voxel Material menu also lists the library as flat materials.
- **Bake:** voxel paint bakes as base colour, roughness and metallic; relief
  bakes as normal maps.
- **Density cost** (`tests/bench_voxel_density.cpp`, 2026-11-19): per-event
  sculpt and paint cost grows roughly 5–10x from 96 to 384 voxels across.
  Sculpting and plain painting stay within a 60 Hz frame up to 384.
  Pattern painting reaches about 23 ms per event at 384. Entering or
  remeshing reaches about 0.9 s at 384.

## Remaining steps, in order

The open items, as a checklist: [remaining work](VOXEL_FIRST_TODO.md).

Order agreed 2026-11-21: export without UVs (step 3) next, then smart
materials (step 2), then performance (step 4). Smart UV Project's many
small islands and the space they leave unused are the pain step 3 removes.

### 1b. Flat paint over relief paint (done 2026-11-21)

A flat voxel Paint stroke used to replace the relief paint's colour,
roughness and metallic wherever it reached, leaving only the relief's
height: one coat painted a pattern's detail out. It now tints: each relief
texel moves by what the stroke does to the voxel paint beneath it
(`ReliefPaintStamp::Mode::tint`), per armed channel, so the detail over the
voxels survives a coat and the tint matches bare voxels. Patterns and brush
images still lay new relief paint.

### 1. Paint detail finer than the voxels (in progress)

Landed 2026-11-20: storage, undo, saving, packing, and rendering in the
viewport and both tracers; Voxel Paint strokes with a Pattern, brush image or
over existing relief paint write it; the bake reads it; brushes, tubes and
stamps that move the surface more than ~0.75 voxel clear it there. Voxel
Sculpt has no displacement brushes (Move, Grab and Snake Hook are Surface
mode's), so there is nothing to carry. `render.gpu_path_trace` checks the
paint on the OpenGL tracer against the CPU. Step 1 is complete.

Colour, roughness and metallic are stored per voxel and reach the screen
per vertex, so sharp colour detail needs a high voxel density. That
density is where performance falls off.

- **Storage.** Extend the surface relief layer (object space, independent
  of the voxel grid) so each cell's patches hold colour, roughness,
  metallic and a coverage weight beside the heights. Keep its per-axis
  triplanar patches, borders, sparse storage, undo records, scene layers,
  saving, GPU table and bake hook.
- **Rendering.** The viewport, the CPU tracer and both GPU tracers blend
  the layer over the voxel paint by its weight, per fragment or per hit.
  The viewport mesh shader and both GPU tracers already sample relief per
  fragment through the shared `src/shaders/surface_relief.glsl`, so this
  extends that shader and the GPU table rather than adding a new viewport
  path.
- **Painting.** Voxel Paint strokes (flat material, image coverage and
  Pattern) write the layer at its texel density as well as the voxels. The
  voxels keep the volumetric paint that carving reveals; the layer is the
  sharp surface finish.
- **Edits after painting.** Before building this part, check each
  displacement brush (Move, Smooth, Inflate, Grab, Snake Hook) on a painted
  surface and record whether voxel paint stays with the surface or is left
  behind. Where it stays behind, carry voxel material with the displacement
  field. Then:
  - displacement brushes carry the layer with the surface, the same way,
    so a dragged or smoothed feature keeps its sharp finish;
  - adding or removing clay clears the layer in the changed cells, so stale
    surface colour never floats over new clay;
  - remesh and transforms keep the layer, as they keep relief;
  - clearing never leaves the surface unpainted: the voxel paint underneath
    shows through, so the result is softer, not blank. This is intended
    behaviour.
- **Bake and export.** The bake reads the layer for base colour, roughness
  and metallic.
- **Acceptance:**
  - a 96–128-voxel sculpt holds paint as sharp as relief;
  - a painted feature dragged or smoothed keeps its sharp paint;
  - undo/redo and save/reopen are exact;
  - the CPU and GPU tracers agree;
  - per-event paint latency stays under 16 ms at 128 voxels across with a
    typical brush, including Pattern, so this step does not depend on
    step 4.

### 2. Smart materials on voxels

Edge wear, cavity dirt, top-down dust and thin areas need curvature,
occlusion and orientation. Texture paint gets these from a UV bake; a voxel
sculpt has them directly from its distance field.

- Compute the mask inputs from the field: curvature from the density
  Hessian or neighbour differences, cavity and occlusion from short-range
  field samples, orientation from the normal, thickness from inward
  samples.
- Apply the 15 shipped smart materials to a voxel sculpt as fills into the
  step-1 layer and the voxels, so wear and dirt follow the sculpt.
- **Editability (decided 2026-11-30).** The user
  rejected sculpt layers as effortful, so masks stay automatic and
  immediate, not a layer stack to manage. Each smart material is one
  re-runnable fill. Every shipped smart material starts with an opaque base
  layer, so the last one laid is the whole look: the object remembers that
  one (project extension `sculpt.voxel_smart`), and Re-apply recomputes the
  masks on the new form. One Ctrl+Z takes a laying back.
- **Done 2026-11-30** (`dcc/voxel_smart_material.hpp`): maps measured per
  surface voxel from a one-byte density snapshot on a worker (about 0.2 s
  for 45k surface voxels); each graph split where it first reads a map, the
  part before rendered as tiles and read triplanar (one tile across the
  sculpt's largest side, over the fill's scale), the rest run per voxel.
  Fills' height lays as relief (2026-11-30): each layer with a height
  output masked as its colour is, read from its tile at each relief texel
  so detail finer than the voxels survives, a twenty-fifth of the sculpt's
  side deep as a pattern's is. Where no height layer covers, relief already
  there stays, unless the material laid before had height: then replacing
  it flattens its relief. Neighbour-reading nodes after a map read run over
  the surface cells (2026-11-30): blur and sharpen by repeated averaging
  over neighbouring surface cells to the image blur's spread; warp,
  directional warp and slope blur by pushing along the surface gradient
  (least squares over neighbours, in the tangent plane) and reading back
  trilinearly from the surface cells; edge detect from that gradient; all
  in tile units, as the image nodes are. Transform takes a cell's place
  across the plane its surface faces most (as triplanar reads it), moves it
  as the image node moves UVs, keeps the repeat of the tile nearest the
  cell, and reads the surface cell nearest that point: exact on faces
  square to an axis, approximate across bends. Normal from height takes the
  surface gradient along that same plane into the image node's
  tangent-space normal; the curvature filter is the value against its
  surface-blurred self; the occlusion filter samples twelve directions
  along the surface at a quarter, half and all of its radius. Every node
  now has a surface form.
- **Acceptance:** wear and dirt land on edges and crevices without UVs, and
  re-applying after further sculpting follows the new form.

### 3. Export without touching UVs

"Without UVs" means without hand-made UVs: the export still produces an
ordinary mesh with UVs and PBR textures, but the computer makes the UVs and
nobody marks a seam or arranges an atlas. Engines still need UV textures, so
the only manual step left is export.

Two tiers (agreed 2026-11-21):

- **Static assets, fully automatic (first).** Better automatic charting and
  packing, measured against the baseline. Nobody reads these UVs; they only
  have to bake cleanly and use the texture well.
- **Assets for animation or hand painting: automatic but legible (later).**
  Islands per part rather than per optimizer chart: kitbash parts and joins
  are already separate pieces ("face sets from parts"), and a sculpt without
  that structure is split at concave creases and narrow necks (limb into
  torso). Each part's cut goes where it shows least (underside, back,
  concave creases); Strict Seam Unwrap flattens each island; then pack.
  The result is one island per arm, leg, head or plate with seams where an
  artist would put them, shown so a disliked cut can be moved -- an edit,
  not a start from nothing. Run it on the retopologized mesh, the one that
  will be animated.

- **Early version (can ship before steps 1–2 if assets are needed sooner):**
  current xatlas settings and the existing bakes (base colour, roughness,
  metallic, normals from relief), written to glTF in one action. Packing
  quality and step-1 colour come later.
- **One action:** decimate (or detail-keeping retopology), automatic UVs,
  bake base colour, roughness, metallic, normals from relief, and step-1
  colour, then write glTF and textures.
- **Packing:** automatic unwraps under-use the atlas. Baseline measured
  2026-11-21 ([UV unwrap baseline](UV_UNWRAP_BASELINE.md)): Smart UV Project
  fills 19-37% with hundreds of islands on organic sculpts; xatlas fills
  45-68% with little stretch but still 84-270 islands. Targets are in that
  document. Then improve packing (stronger
  xatlas options, rotation, tighter padding, chart scaling by visibility)
  and pick the texture size from a target texel density.
- **Hand UVs:** baking onto user-made UVs works the same, for budgeted
  hero assets.
- **xatlas tuning (done 2026-11-22):** no xatlas option reaches the
  targets. Chart cost does not control island count -- xatlas refuses any
  face more than ~73 degrees off its chart's plane, so lumpy organic
  surfaces split into hundreds of near-flat charts whatever the weights --
  brute-force packing gains 3-9 points of fill at 20-90x the time, and
  rotation little. The vendored xatlas now turns charts instead of
  mirroring them. Details in the [baseline](UV_UNWRAP_BASELINE.md).
- **Next (agreed 2026-11-22): a charting pass of our own.** Start from
  xatlas's near-flat charts and merge neighbours greedily, longest shared
  border first, keeping a merge only when the patch is still a disk and
  flattens (conformally, as Strict Seam Unwrap does) without flips and
  under a stretch limit; then pack the far fewer charts, where brute-force
  placement becomes affordable. Large curved patches also move toward the
  legible per-part islands of the second tier. Re-measure on truly
  decimated meshes once there is a decimator: the baseline's stand-ins are
  evenly tessellated voxel re-extractions. First version measured
  2026-11-22: islands halved or better on five of six meshes at xatlas's
  stretch; degenerate triangles, speed (30 s on a 37k-triangle rock) and
  fill are open -- see the [baseline](UV_UNWRAP_BASELINE.md).
- **Acceptance:**
  - one action from a painted voxel sculpt to an engine-ready glTF;
  - measured atlas fill;
  - no visible seams at the chosen texel density.

### 4. Performance at high density

Needed less once step 1 removes the need for very dense grids, but still:

- Measure GPU chunk upload and draw cost at 256–384 voxels across, with a
  timed in-app stroke.
- Speed up pattern painting at large brushes and densities (it samples the
  graph per cell and per relief texel).
- Bring entering or remeshing at high density (about 0.9 s at 384) down,
  or move it off the interactive path.

## Design notes (2026-11-21)

From a discussion with the user about resolution, UVs and texture painting.

### Why voxel paint alone does not scale, and what does

Paint stored in the voxels is limited by the voxel grid twice over: its
samples grow with the surface at the grid's density, and it reaches the
screen one colour per mesh vertex. Per-event sculpt and paint cost grows
about 5-10x from 96 to 384 voxels across; 384 across is only about 900k
surface samples on a cube, roughly a 1K texture. Detail like a 4K texture
would need 1,500+ voxels across -- tens of millions of triangles and
gigabytes -- which is not interactive, and past the ~400-across voxelize
budget.

Relief paint is the scaling path: 8x8 texels per voxel per projection,
read per pixel, so a 128-across sculpt holds paint about as sharp as a
1K-across texture and 384 across nearly 3K, while sculpting stays at a
cheap density. The voxels keep the coarse volumetric paint that carving
reveals and that flat strokes tint.

### Relief paint against UV texture painting

Both cost, per dab, the texels the brush covers (brush area times texel
density), independent of the object; display is constant per pixel in
both. The constants favour texture painting:

| | UV texture painting | Relief paint |
|---|---|---|
| Where a dab runs | GPU paint session | CPU |
| Texels written per surface point | 1 | 3 projections, plus 2-texel borders on each 8x8 patch |
| Finding a texel | direct, through the UVs | hash lookup of the cell |
| Storage per core texel | 1 (atlases often leave 30-50% empty) | about 6.75 (3 projections, 12x12 patch for an 8x8 core); only where painted |
| Display per pixel | 1 texture read | table lookup plus 3 projections |

Not yet measured side by side; a matched-texel-density benchmark belongs to
step 4. If relief proves too slow, the known levers are GPU dabs, as
texture paint has, and dropping minor projections on near-flat surface.

### UVs and animation

Deformation (skinning, blend shapes) needs good topology -- edge loops
around joints and mouth -- not legible UVs: UVs ride on the vertices
whatever their layout. Legible islands matter when a person works in UV
space: 2D texture editing, later revisions, UVs shared across a
character's LODs, trim sheets and UV-driven shader effects, handing the
asset to a texture artist, and seams kept out of sight. Hence the second
tier of step 3, and why it runs on the retopologized mesh. Production
retopology is a known gap in the roadmap.

### High-resolution PBR without hand UVs: two routes

1. **UV-free main loop.** Relief paint for sharp colour, roughness and
   metallic; relief height (brush images, patterns) for pores, scratches
   and weave, baked to normal maps; voxel paint underneath. All of it
   survives further sculpting, remeshing and transforms.
2. **Hybrid finish.** Automatic unwrap, bake voxel and relief paint to
   base colour, roughness, metallic and normal (**Apply to material**
   already writes them onto the object), then texture paint on top with
   the full layer stack, the bake as the first pass. For layered smart
   materials, UV-space effects, or 4K+ detail beyond what relief holds.

The catch with route 2: it binds the work to that mesh and its UVs.
Sculpting again afterwards means carrying texture layers across with the
projection bake, a lossy one-way step, so route 2 is a finishing stage,
not part of the loop. To check when building the export: whether a paint
session starts from the applied bake maps as its bottom layer or starts
blank over them; if blank, bring the bake in as the first paint layer.
