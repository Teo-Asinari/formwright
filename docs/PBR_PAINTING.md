# PBR painting and baking vertical slice

`PbrMaterialDocument` stores seven linear-float channels: base color,
roughness, metallic, tangent-space normal, height, emissive, and opacity.
Documents contain ordered paint layers and groups. Layers have independent
channel visibility, masks, opacity, and normal/multiply/add/screen blending.

The headless `paint_stroke` implementation is the deterministic reference for
accelerators. It resamples strokes using brush spacing, interpolates pressure,
applies hardness/falloff, wraps UVs across texture boundaries, and returns the
dirty pixel extent for incremental tile upload/compositing. `GpuPaintBackend`
defines the context-loss-aware acceleration boundary. The existing OpenGL tile
storage can upload the returned composite and dirty region; a compute/raster
implementation of the brush itself remains future production work.

`bake_mesh_maps` provides deterministic normal, approximate ambient occlusion,
curvature, normalized position, and thickness maps using planar projection and
a CPU z-buffer. It is intentionally a correctness-oriented vertical slice, not
a replacement for UV-aware cage ray casting.

## Procedural materials, fill layers and masks

`include/dcc/material_graph.hpp` is a Substance Designer-style node graph:
tileable generators (Perlin, cells, tiles, shapes, gradients), filters
(levels, blur, warps, slope blur, histogram scan, gradient map, HSL,
normal/curvature/AO from height) and a 15-mode blend node, with named outputs
that map onto the paint channels. Graphs are plain data: built in C++, in
Python (`_andcc_material`), or read from `formwright.material/1` JSON, and
rendered headless with `formwright_cli --material`. `input` nodes read baked
mesh maps (curvature, ambient occlusion, ...) and fall back to a constant, and
`material_preview_inputs` stands in a baked swatch so smart-material masks
show on a thumbnail. `scripts/make_example_materials.py` writes the library in
`resources/materials`: 25 materials. They cover metals (brushed aluminium,
polished gold, copper patina, cast iron, galvanized steel, chrome, rusted
steel, worn painted metal), stone and ground (brick, concrete, cobblestone,
marble, granite, sandstone, slate tiles, asphalt, forest ground), ceramics
and plaster (ceramic tiles, terracotta, stucco), and organic and synthetic
surfaces (wood planks, leather, fabric weave, rubber, glossy plastic). Run it
with the build directory's `_andcc_material` on `PYTHONPATH`; on Windows
that is the Release folder with Python 3.12.
`scripts/make_creature_materials.py` adds 16 more for creature sculpts, and
needs no compiled module (it writes the JSON directly): eldritch surfaces
(veined flesh, pallid wet skin, bruised flesh, wrinkled membrane, chitin
plates, iridescent scales, sucker skin, barnacle crust, slime, eye cluster)
and surreal-cartoon ones (polka-dot toy, candy stripes, harlequin diamonds,
plasticine thumbprints, sickly cel paint, felt plush), 41 in all. The flat
brush materials (`dcc::default_brush_materials`) carry matching single-value
presets that also use emission and subsurface: raw, bruised and necrotic
flesh, pallid skin, membrane, tentacle, chitin, eyeball, mucus, bile, void
ink, glowing ichor, abyssal glow and witch-light eyes; and toy plastics,
bubblegum, candy apple, gummy, greasepaint white, toon sickly green and
rubber-hose black. Every brush material carries a category path, a line on
what it is for and tags (`dcc::procedural_material_info` files the
procedural ones by file stem), which the viewport's material library shows
as a tree, a search and a hover card. `dcc::import_texture_set`
(`dcc/texture_set.hpp`) reads a downloaded folder of texture maps by their
file names into the same kind of pattern (`dcc::PaintPattern::from_images`),
saved as a 512 px copy that the viewport lists after the graphs. `material.gpu_graph` renders
every shipped material on the CPU and GPU and bounds the difference.

In the viewport, `Ctrl+F` adds a fill layer rendered from a library graph
(at most 1K on the CPU, filtered up by the GPU and repeated `Ctrl+U` times),
and `Ctrl+M` gives any layer a gray mask that strokes can paint black or
white. The composite is now shader-blended: each layer reads the stack below
it from one of two target sets and writes the other, so the separable modes
(overlay, soft light, darken, lighten, difference, subtract) and masks cost
one full-screen pass per layer, as the fixed-function modes did. The original
four modes keep their exact premultiplied forms, and
`dcc::blend_premultiplied` is the formula both the shader and the CPU
flattener use.

`dcc::GpuMaterialGraph` (`src/gpu_material_graph.cpp`) evaluates the same
graphs on the GPU: one fragment pass per node (six for a blur) into RGBA32F
textures, with the CPU evaluator's wrapping, bilinear convention and integer
hash reproduced in GLSL, and noise normalisation done by a min/max reduction.
`material.gpu_graph` renders every node and every shipped material both ways
and bounds the difference (mean 2e-3, 99th percentile 2e-2). A 2K brick wall
takes about 0.4 s on an Intel UHD P630 against 3 s on the CPU. The viewport
renders fill layers (at one repeat's worth of texels, so a fill tiled eight
times renders an eighth of the size) and mask generators through it, falling
back to the CPU evaluator if a shader will not build.

`dcc::bake_uv_maps` (`src/uv_bake.cpp`) is the UV-space baker those graphs
read: it rasterises the low mesh in UV space and ray casts, through the path
tracer's BVH, either the low mesh itself or a high mesh under a cage. Per
texel it produces cosine-weighted ambient occlusion, curvature (how far the
surface a radius away falls below or rises above the tangent plane, so hard
edges read convex without smooth normals), thickness, world and tangent-space
normals, position, high-against-low height and coverage, then dilates every
map past the islands. In the viewport `Ctrl+G` bakes the painted object (512,
on demand, cached per mesh revision), re-renders fill layers against the bake
and replaces the active layer's mask with a generator: edge wear, cavity dirt,
top-down dust or thin areas. The older planar `bake_mesh_maps` stays as the
headless oracle it was. A bake from the **Bake** tab (`Ctrl+Alt+B`) onto
the painted object makes its source the high-poly here too: both meshes are
gathered in world space, the paint bake runs at up to 1K, and the
high-poly's tangent-space normal and height are written into a "Baked
details" layer just above the base.

In Paint, `Ctrl+E` opens the material browser:
- **Contents:** every material and smart material, as thumbnails. Clicking
  a material adds a fill layer; clicking a smart material applies it. The
  wheel scrolls the browser.
- **Thumbnails:** rendered at the size the cells take on screen, shaded at
  twice that and filtered down. Their roughness and metallic maps are lit
  by a point key and a soft sky (`dcc::shade_material_thumbnail`), so metal
  reads as metal. Smart materials use their flattened channels.
- **Rendering:** thumbnails render on a worker and are cached in
  `thumbnails/` beside the other settings, keyed by file, size and drawing
  version, so reopening is immediate.

## Smart materials and mask stacks

A layer mask is a `dcc::MaskStack` (`include/dcc/smart_material.hpp`): a
start value and effects applied in order -- paint (strokes, with their own
coverage), generator (a graph with a `mask` output over the bake), fill and
levels -- each with an op (normal, multiply, add, subtract, min, max) and an
opacity. Only the paint is pixels. In the viewport each generator is cached
as a GPU texture and one shader pass flattens the stack into the mask the
composite samples; a stroke on the mask repaints the paint effect and
flattens again. When the mesh changes under a bake, every fill and generator
re-runs. Smart materials (`formwright.smart_material/1`, graphs embedded) are
stacks of fill layers under mask stacks. Fifteen ship in
`resources/smart_materials`, written by `scripts/make_smart_materials.py`
from the library above and the five mask generators. Examples include
edge-worn gunmetal, chipped blue paint, oxidized copper, mossy stone, worn
gold leaf, scorched metal and peeling plaster.
and the user's own save under `~/.config/formwright/smart_materials`
(`%LOCALAPPDATA%\Formwright\smart_materials` on Windows). Project format 22
stores each mask's stack JSON and paint texture beside the flattened mask.
Project format 23 also stores 16-bit normal and height texels. Their viewport
layers, composites, and undo tiles use RGBA16; separate normal and height PNGs
export at 16 bits per component. Engine packing presets still export 8-bit PNGs.
The high-poly bake and the CPU material-graph fallback upload normal and height
through RGBA16 sources, so those paths preserve values between 8-bit steps.

## Filter layers

`Ctrl+Shift+N` adds a filter layer: no texels of its own, it changes what
the stack below it composited to, in the channels that were armed when it
was added, as far as its opacity and mask reach. `Ctrl+Shift+F` steps
through the presets (`dcc::layer_filter_presets`: levels for contrast,
brightness, darkness and flattening; HSV desaturate and hue shift; invert;
two blurs and a sharpen).
`dcc::LayerFilter` is the one definition: `filter_over` is what the CPU
flattener (and so every export) applies, the composite shader carries its
GLSL twin, and `paint.composite_gpu` holds the two within 2e-4 over every
kind and preset. Filters work on straight colour and premultiply again, so
alpha never moves and an unpainted texel stays unpainted. Blur and sharpen are spatial: an alpha-weighted Gaussian
(`blur_premultiplied`, radius a fraction of the texture so it reads the same
at every resolution), so unpainted gutter texels lend no colour and island
edges do not darken; sharpen is an unsharp mask on it. The CPU flattener
composites a stack holding one a whole layer at a time; the viewport copies
the backdrop, then per channel runs a row pass and a column pass into float
targets and mixes the result in, and composites such a stack whole rather
than by dirty rectangle. `paint.composite_gpu` holds these passes to the CPU
within 2e-4 too. Projects store a layer's filter from
format 24, and smart materials carry filters with the channels they change.

## Anchors

`Ctrl+I` makes the active layer's mask follow a layer below it: an `anchor`
mask effect reads the stack composited up to and including that layer, in
the channel being edited, as gray (`dcc::anchor_value`: luminance for base
colour and emissive, red for the rest, premultiplied). Pressing it again
moves the anchor one layer further down. Levels and the other mask effects
after it shape it as they do a generator's output -- wear on painted height,
dirt where the paint is dark. The viewport evaluates an anchor by
compositing the stack only up to its source (`composite_end`) and reducing
that channel with `anchor_program`; masks are refreshed bottom up, so an
anchor sees the masks below it current. Because every change to a layer is
now a history record, anchors re-run whenever the history moves, once a
stroke lands. An anchor names its source by layer id, which projects keep
from format 25; one naming a layer that is gone, or not below, reads black.
Smart materials keep anchors whose source is one of the material's own
layers, saved as that layer's position in the material and rewritten to the
new layers' ids on apply; an anchor reading a layer left out (plain paint)
is dropped, and saving says how many.

## ID masks

`Ctrl+Shift+I` arms an ID pick: the next click on the painted object masks
the active layer to the region under it, Substance's colour selection. The
bake (`dcc::bake_uv_maps`) writes two ID maps beside the others:
`material_id` (each triangle's material slot within its object) and
`face_set_id` (sculpt face sets, 0 a dark gray), coloured by
`dcc::id_map_color` and taken from the high-poly's triangles when baking
from one. They stay flat per region: dilation copies a neighbour into the
gutter instead of averaging. The mask is an ordinary generator effect --
an `input` of the ID map into a `color_match` node (up to 16 colours, a
tolerance and a soft falloff, CPU and GPU held equal by
`material.gpu_graph`) -- so it saves, undoes and travels in smart materials
as any generator does; `dcc::id_mask_of` reads the picks back. Shift+click
adds a region and stays armed; right click disarms. A new ID mask reads face
sets on a one-material object that has them, materials otherwise; the
parameter panel switches the map (dropping the picks, which name the other
map's colours) and sets the tolerance. `Ctrl+G` steps library generators
without touching an ID mask.

## Freeze

A mask decides where a layer shows; the freeze decides where strokes land.
It belongs to the painted object, not a layer, and holds back every tool,
the fill bucket and mask touch-ups alike, so parts that share a material can
be painted in isolation. `Ctrl+Alt+I` arms picking: each click freezes the
UV island under the pointer, or thaws it if it is already frozen, until a
right click. Pressing `Ctrl+Alt+I` again picks by the next kind of region:
UV island, material slot, face set. `Ctrl+Alt+M` inverts, so only the picked
regions take paint; the Paint tab's Freeze shelf also bypasses and clears
it. Frozen areas show dimmed and hatched in blue.

The picks are rasterised in UV space at the paint resolution into an R8 map
(`Viewport::ensure_paint_freeze`), rebuilt when the picks, the mesh or the
resolution change. The finish pass also freezes the gutter within three
texels of a frozen texel, so island-edge texels and the seam skirt cannot
take a stroke that bilinear sampling would bleed into the frozen side. The
dab and fill shaders discard frozen texels. The freeze is session state: it
is neither saved nor undone, and island picks are numbered by the layout, so
a topology change can move them.

## Layer folders

`Ctrl+Alt+N` puts the active layer in a new folder; `Ctrl+Alt+K` moves a
layer into the folder just above it, `Ctrl+Alt+J` out over the top of its
folder. Folders pass through, as Impasto's groups do
(`dcc/layer_folders.hpp`): a member composites into the stack as it would
outside, its opacity scaled by every folder holding it, hidden when any is.
A folder has no texels (1x1 targets, saved as transparent constants), no
mask and no blend mode, and strokes on it are refused. Members sit
contiguously below their folder; `Ctrl+Shift+J/K` moves a folder with its
members and stops a member at its folder's edge. The J chords (`Ctrl+J`,
`Ctrl+Shift+J`, `Ctrl+Alt+J`) need the brush on; with it down they are
Object mode's Join. Deleting a folder hands
its members to its own folder. Each operation, membership included, is one
undo step: the order record carries the members' state changes. Projects
store the folder flag and parent id from format 27, refusing a member that
is not below a folder; smart materials do not carry folders.

## Parameter panel

A filter layer, or a layer whose mask holds an anchor, lists its values in
the paint HUD under `parameters`, each on a track: the filter's own
(`dcc::layer_filter_params`: levels' input and output range and gamma, HSV's
hue, saturation and value, blur's radius in texels, sharpen's radius and
amount), then the anchor's channel and strength. `Ctrl+;` and `Ctrl+'` pick
one; `Ctrl+[` and `Ctrl+]` move it a step, `Shift` a tenth of one.
`dcc::nudge_layer_filter` keeps a filter valid as it moves (the levels input
range stays open, hue wraps), so what the panel makes a project reads back.
Presses of one value on one layer are one undo step: `TileHistory::
merge_states` folds an edit into the newest step when that is the same edit
continued, and drops the step if the value comes back to where it began. A
filter edited by hand is renamed from its preset to its kind.

The paint HUD fits its window. Key hints are in the F1 overlay rather than
the panel; when the rows are still too many, `dcc::fit_panel_rows` shows the
layer list as a window around the active layer, then drops minor readouts
(swatch, undo counts, tip, stencil, bake, export, mask effect rows), then
cuts from the bottom -- keeping the message about the last key -- with a
"... N more" row for what it cut.

## Tri-planar fill projection

`Ctrl+Alt+U` switches the active fill layer between UV mapping and
tri-planar projection (`dcc::FillProjection`). Tri-planar lays the tile
along the object's three axes, in its own space, and blends the three by how
squarely the surface faces each (`dcc::triplanar_weights`: |n|^sharpness,
normalized), so it runs across UV seams and does not stretch where the
unwrap does. One repeat spans the object's longest bounding-box side, and
`Ctrl+U` multiplies that as it does a UV fill. The blend's sharpness (1 to
32, default 4) is in the parameter panel; presses within a frame re-render
the fill once.

The pass rasterises the mesh in UV space, as the dab pass does, so each
texel samples at its own object position and normal. Normal outputs are
bent in object space by the UDN blend (`dcc::triplanar_normal`: a flat map
on every plane returns the surface normal exactly) and taken into the
texel's tangent frame through the inverse of the mesh shader's cotangent
frame, which the two shaders now share (`kCotangentFrame`); in UV space its
derivatives are the tangent and bitangent. The seam skirt now carries each
border vertex's normal, found by its position and UV, and is drawn first so
the gutter holds the projection too; the mesh then overwrites everything
inside the islands. The skirt's frame is degenerate along its band, so its
normal texels are flat. Projects store the projection and sharpness from
format 26; smart materials carry `fill_projection` and `fill_sharpness`.

## Paint symmetry

`X` (or `Shift+X`), `Shift+Y` and `Shift+Z` mirror strokes over the painted
object's own axes, through its origin; two axes paint four copies, three
eight (`dcc::mirror_images`). The dab shader does it per texel rather than
per dab: the vertex stage projects every mirror image of the texel's point
(clip x, y, w with the view depth packed into z, which keeps eight images
inside GL 3.3's varying budget), and the fragment stage paints the texel
with its strongest image's coverage -- the image under the brush and the
surface the camera sees. So a stroke on the visible side paints the hidden
one, and near the mirror plane, where a texel and its image are both under
the brush, one stroke still paints once. The mirror is exact in 3D: a round
screen-space dab covers an ellipse on a surface seen at an angle, and its
image is that ellipse mirrored, which on screen can look wider or narrower
than the dab. The coverage pass is the same program, so undo captures the
mirrored tiles. Smudge and clone fetch from where the pointer is, which a
mirror image is not, so they paint one side only. A mesh that is not
symmetric gets paint only where its mirror happens to meet its surface.

## Paint tools

`B` cycles paint, blur, sharpen, smudge, clone and the fill bucket. The
reworking tools share the dab pass: before it the layer's channels are
blitted to the session's second target set, and the pass writes
`mix(texel, tool(texel), coverage)` for armed channels instead of blending
over, so a texel never reads its own new value. Smudge and clone fetch from
elsewhere on the surface through a screen-space UV target of the painted
object (rebuilt with the depth prepass): smudge reads each texel's screen
point minus the motion of the dab that covers it most, clone its point plus
the offset the stroke's first dab fixes from the Alt+click source. The fill
bucket reads the same target under the click, finds the UV island there
with `uv_island_at`, and rasterises just that island's triangles in UV space
as one undo step.

Texture brushes share the sculpt brush alpha and screen stencil. The dab
pass samples the alpha in each dab's own frame -- scaled by its radius,
turned by a per-dab angle (random with `Shift+J`, or along the stroke when
the alpha follows it) -- and multiplies the batch's coverage by the stencil
exactly as `dcc::sculpt_stencil_weight` does. Scatter and size jitter move
and shrink dabs by a hash of each dab's serial in the session, so the
coverage pass that finds the undo tiles and the dab pass that paints place
every dab identically; the coverage pass keeps the round footprint, a
superset of the alpha's. The view draws the stencil on the painted object and
the alpha at the pointer with these same mappings, and reads PSD alphas
([brush images](BRUSH_IMAGES.md)), with **Normalize levels** for dark ones.
Ctrl+Z and Ctrl+Y (or Ctrl+Shift+Z) step the paint history, with the brush
down too (Tab, Object mode, P) when the scene has no edit to take back. A
mesh's first paint session starts at **Texture size > New paint** (1K, 2K,
4K); later sessions keep the size its layers were made at.

## Brush dynamics and presets

The Paint tab's **Brush preset** row applies a saved brush. A preset sets
hardness, opacity, spacing, scatter, size jitter, random rotation and the
dynamics; it leaves size and colour alone. Eight ship:
- Basic round, Soft airbrush, Hard ink, Pressure taper;
- Spatter, Stipple, Chalk, Colour variation.

**Save brush preset** keeps the current brush as "My brush N" in
`brush_presets.tsv` beside the other settings (one preset per line;
unknown keys and malformed values are skipped).

**Brush dynamics** (`dcc/brush_dynamics.hpp`) folds out below:
- **Pressure:** pen pressure can drive opacity (as before) and size. Size
  runs from **Smallest size** at no pressure to the full radius, both read
  through **Pressure curve** (above 1 needs a firmer press).
- **Variation per dab:** opacity, angle, and hue, saturation and value
  jitter.
- **Dabs per step** lays up to eight dabs at each spacing step, each
  scattered and varied on its own.

Every choice is a hash of the dab's serial (`dcc::dab_random`), so the
coverage and paint passes agree and undo/redo is exact. Colour jitter varies
each dab's base colour. The shader lays a batch's dabs over each other in
order, so a batch of one colour is exactly the old single-colour result.
`dcc::jitter_color` is the CPU twin of the GLSL. The defaults paint as
before. `paint.brush_dynamics` tests the arithmetic.
`scripts/verify_brush_dynamics.py` paints every preset in a private session
and checks colour variation and undo/redo.

## GPU paint sessions: layers, undo, persistence

The viewport paint session is the GPU counterpart of the document above. It
owns one RGBA8 render target per channel per layer, plus one composite set that
binds into the slots the mesh shader samples. Layer textures hold
**premultiplied** alpha, so painting onto a transparent layer keeps its colour
instead of fading toward black, and every blend mode is one fixed-function
blend equation: normal `(ONE, ONE_MINUS_SRC_ALPHA)`, multiply
`(DST_COLOR, ONE_MINUS_SRC_ALPHA)`, add `(ONE, ONE)`, screen
`(ONE, ONE_MINUS_SRC_COLOR)`. That is the premultiplied twin of
`PbrMaterialDocument::composite` for the flat, unmasked, ungrouped subset the
viewport exposes; the CPU `paint_stroke` path remains the reference the GPU has
to agree with.

`dcc::TileHistory` (`include/dcc/paint_undo.hpp`) is a separate undo system
from the transactional scene journal, deliberately: texel edits are megabytes
per stroke and belong in image undo, not global undo. One stroke — mouse-down
to mouse-up — is one record holding every 128-pixel tile it touched, in the
layer it touched it on (a key's channel field is `layer * 6 + channel`, so a
record still restores its own layer after the active layer changes). Rules the
headless tests in `tests/test_paint_undo.cpp` pin down:

- Tile coverage is clipped to the image and snapped to the grid, with partial
  border tiles.
- Capture is **sparse**: distant UV islands contribute their own tiles without
  the bounding rectangle spanning the empty atlas between them, and a tile named
  twice is captured once.
- A stroke that would exceed the memory budget is rejected *before* any capture
  work, marked non-undoable, and still paints.
- The oldest committed stroke is evicted first when the budget fills.
- A new stroke drops the redo branch; a failed restore rolls the whole record
  back rather than leaving channels half-undone.

The viewport derives the dirty rectangles from the dabs themselves: a second
pass of the dab program in coverage mode rasterises the same UV-space predicate
and reduces it to a per-tile mask on the GPU, and only the channels the brush
actually writes are captured. "Actually writes" is now a six-way answer: each
channel carries its own armed flag, so one stroke can lay down base colour,
roughness and metallic together in the single MRT pass it already makes (a
disarmed channel's zero alpha leaves it untouched by the same blend), and the
record it commits holds those three channels' tiles and no others.
`tests/test_paint_undo.cpp` pins that: a stroke arming three of six captures
three tiles per touched grid cell, the other three are neither captured nor
restored, and one undo takes all three back at once.

Procedural edits share that timeline without holding texels. A fill's
material or repeats, a mask generator or how it combines, and a layer's blend
or opacity are recorded as the layer's parameters before and after
(`StateDelta`, serialised by `layer_procedural_state`); undo hands them back
and the viewport re-renders the fill and re-flattens the mask. That is sound
because a fill layer's channels are owned by its graph: strokes on them are
refused (its mask, or a layer above, takes paint), so a re-render never
discards painted work. Layer visibility is recorded the same way.

Records name layers by a session-unique id, not by stack position (a tile
key's channel field is `id * 8 + slot`), so deleting and reordering layers
(`Ctrl+Delete`, `Ctrl+Shift+J/K`) are undo steps too: the stack's order is
one more state, under `kLayerOrderTarget`. A deleted layer leaves the stack
but keeps its textures in `PaintSession::removed` while any record's order
still lists it (`layer_ids_held_by`); once none does -- the redo branch
dropped, the record evicted, the history cleared -- it is freed. Adding a
layer or a mask and applying a smart material are still not undo steps, but
Adding a layer -- blank, fill, or every layer of a smart material at once
-- is an order change the same way, so undo takes the new layers out and
redo puts them back as they were, fills and masks included. Adding a mask to an existing layer
(`Ctrl+M`, or a generator on an unmasked layer) is recorded as the layer's
state gaining a stack; undo drops the stack and leaves the mask textures
dormant, which is why "has a mask" means `PaintLayer::has_mask()`, not a
nonzero texture. A bake clears the history, because it
rewrites a layer's texels without a record.

The `.andcc` project file is versioned and checksummed. It includes the
transactional scene, a complete editable preview snapshot (UV geometry,
hierarchy, PBR draws/textures, lights, cameras, and stable object IDs), complete
material/layer documents, opaque named volume payloads, journal bytes, and
painted GPU channel stacks: per object, the resolution and, per layer, its
name, visibility, opacity, blend mode and seven RGBA8 channel images.
Eight-bit storage is what makes this usable; the linear-float document would
need hundreds of megabytes per layer at 2K. Saving writes a temporary file,
retains the last good file as `.bak`, and installs the new file with a
same-directory rename. Loading rejects bounds/checksum/version errors and
automatically tries the backup.

The depth prepass the brush rejects against is cached across a stroke and
compared against the whole camera and transform state each frame (yaw, pitch,
distance, target, ortho, transform revision), so an orbit mid-session makes it
stale rather than leaving the brush painting through geometry. That is what
lets middle-drag orbit while left-drag is the brush.

## Choosing what the brush lays down

`include/dcc/color_picker.hpp` is the pure half of the viewport's picker, kept
out of the viewport sources so it can be tested headlessly
(`tests/test_color_picker.cpp`): HSV/RGB conversion, hex parse and format, the
numeric field the scalar channels take, and the one pointer-to-fraction mapping
every track in the widget shares. The H, S and V rows under the square use that
same mapping for their sliders; their typed numbers (hue in degrees,
saturation and value in percent) are parsed in the viewport, where the entry
knows which row it is for.

Two facts the tests pin are load-bearing for the drawing as well as the
arithmetic. `hsv_to_rgb` is exactly `v * lerp(white, hue, s)`, which is why the
saturation/value square can be one bilinear gradient of vertex colours between
white, the hue and black rather than a generated texture; and adjacent hue
primaries are one linear RGB ramp apart, which is why the hue strip is six
gradient quads. Values are the literal RGBA8 texel, not a colour-managed
quantity, so a hex string is an exact, round-trippable name for a paint value
and `parse_hex("C4443E")` is the same paint the `rgb8(196, 68, 62)` preset lays
down.

A colour wheel means nothing for roughness, metallic or height, so those
channels get a 0-1 track and a typed number instead, and the normal channel
keeps the tilt ramp (`0.5 + 0.45 * (t * 2 - 1)` along U) rather than pretending
a tangent-space slope is a colour.

Production-depth gaps (reviewed 2026-11-19) include:
- UDIMs and multi-tile texture sets;
- colour management in the paint pipeline;
- particle and physics brushes;
- GPU baking;
- content-address deduplication and compression of painted channels;
- platform-specific directory fsync.

Layer masks, folders, cage ray-cast baking with dilation, and pen pressure
(through the Windows pointer path) have since been implemented; see above.
