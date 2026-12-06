# Brush images, normal relief and height profiles

In regular **Paint** (`P`), open **Brush image** under **Brush** in the Properties
panel's Paint tab; its folded header names the loaded image and its usage.
**Load Alpha…** (`A`) attaches an image to each dab. **Load Stencil…** (`N`)
places one fixed image over the view. Loading selects that projection; switching
**Projection** retains the other image and its placement. **Clear brush image**
clears the selected source; `Alt+A` clears the brush alpha.

Brush images load from PNG, JPEG, TGA, BMP and PSD. PSDs are read here rather
than by stb_image (which takes RGB ones only): the flattened composite,
grayscale or RGB, 8 or 16 bits, raw or PackBits RLE, with its alpha channel
when it has one -- the grayscale 16-bit files ZBrush alpha packs ship. 3DCoat's
own alphas (`.mclp`) load too: their depth becomes the grey and the alpha. Images
wider or taller than 2048 px are averaged down by a whole factor; a 4K image
cost 256 MB as float RGBA on each side of the bus.

The open section shows the alpha and the stencil side by side as the brush
reads them (the **Read image as** channel applied); the one in use is framed,
a click picks it, and an empty one loads. The view stencil is drawn on the
surface it will paint -- the painted object again, or the voxel or surface
sculpt, with the brush's own screen mapping -- in the accent where it paints
and darkened where it does not, grey while **Use image** is off.
**Stencil on surface** sets how strongly; it is the view only. A brush alpha in
use shows at the pointer as the next dab lays it: the brush radius times its
scale, turned by its rotation, clipped to the brush circle -- on the screen in
Paint, lying on the surface in sculpt and voxel Paint. Thumbnails, the stencil
on the surface and the pointer's alpha stretch a dark image to its brightest
value (packs that peak at a third grey are common); strokes use its values
unchanged unless **Normalize levels** is on. That switch scales each loaded
alpha and stencil so the channel **Read image as** picks peaks at white, for
the brush itself (coverage, relief, voxel masks); the gain is kept with its
channel, so switching it off or changing channel restores the image exactly.
The agent property is `paint.image_normalize`.

**Alpha library...** (in the Brush image section) shows every brush image under
the folders added to it as a thumbnail -- the system file dialog previews no
PSD -- with a chip per folder, type-to-search, and **Click loads as Alpha /
Stencil**; a click loads one and leaves the library open to try the next.
**Add folder...** picks a folder (kept in `alpha_folders.txt` beside the other
settings); a root's chip offers **Remove** (the files stay). These folders are
always looked in when they exist, and cannot be removed: Formwright' own
`alphas` folder beside the settings, every installed 3DCoat's alphas
(`Program Files\3DCoat*\UserPrefs\Alphas` and
`Documents\3DCoat*\UserPrefs\Alphas`, a chip per install) and ZBrush's
`ZAlphas`. `Thumbnails`,
`Thumbs` and `Previews` subfolders, where packs keep their small previews, are
skipped. Thumbnails are drawn with the brush's own reader, stretched to their
brightest value, on a worker as each is done, and cached under
`thumbnails/alphas`. Agent properties: `paint.alpha_library` (open) and
`paint.alpha_library_add` (a folder path).

**Image usage** chooses what an image does:

| Usage | Result |
| --- | --- |
| Coverage | Masks the configured values of the armed channels. |
| Normal Relief | Reads a height profile and derives tangent-space normals. |
| Height Profile | Paints the image into the Height channel. |
| Normal and Height | Derives normals and deposits height together. |
| Normal Map | Applies an RGB tangent-space normal map directly (OpenGL/Y+). |

Selecting a relief usage arms the relevant Normal/Height channels. Other channel
switches remain yours: one stroke can apply a material's color/roughness and
normal/height detail. **Mask material channels** controls whether intensity
masks the configured material values. Normal relief uses the whole image region,
so a dark height profile still has its neighboring slopes. Direct normal maps
use their transparency to gate normal deposition. Coverage still uses the round
brush falloff, pressure, opacity and front-surface visibility.

Choose **Grayscale** for opaque height images, or **Alpha Channel** for images
whose transparency contains the profile. Grayscale uses Rec.709 luminance on
non-color numeric RGB values. Normal and height inputs are data, without sRGB
conversion. Input decoding retains 16-bit precision; normals and heights use the
existing 16-bit paint channels. **Relief strength** controls gradient magnitude;
**Invert relief** reverses raised/recessed detail. Normal relief is slope-composed
with the configured normal tilt and oriented into the destination UV axes.

Height Profile writes a bounded, absolute 0–1 profile using source-over blending,
not additive accumulation. At strength 1 and Height value 1, it reproduces the
image; inversion reverses its gray ramp. Strength scales contrast about 0.5 and
Height value scales that strength. This differs from applying mesh displacement:
the painted height affects shading and export. glTF core export does not embed a
height channel; separate texture export does.

Brush Footprint has independent **Brush scale X/Y** and rotation. For View
Stencil, set **View width/height**, position and rotation. The stencil preview
has independent opacity and rotates in pixel space, matching the paint
projection. `Alt+G`, `Alt+R`, `Alt+S` move, rotate and scale a stencil with the
pointer; Enter/click places it and Escape cancels. Stencil scaling preserves
its current aspect. `Shift+N` hides/shows it. Source image pixels are uploaded
once; changes to interpretation/strength/placement use uniforms. A batch still
rasterizes the mesh once and folds varying normal/height values per dab in
source-over order, without new stroke readbacks. Undo, redo, project save/reopen
and export retain the resulting channel textures. Brush source files/settings
remain session tools and must be reloaded in a fresh application session.

## Voxel and surface sculpting

The shared alpha loader also supplies grayscale/alpha-channel masks to sculpt
brushes. In **Voxel Sculpt**, an image shapes the brush's actual added/carved
geometry; hold Ctrl to carve. Choose an active voxel spacing fine enough to
resolve the image's features. This is the practical geometry counterpart to
height alphas. In Sculpt the section heads the Tool tab as **Alpha**, with
**Alpha library...** and **Load Alpha...** shown even while it is folded.
For the image as real height, pick the voxel **Height Stamp** brush: each press
raises the surface by the grey times the depth (strength times the radius), and
Ctrl sinks it. Drag from the press to size the stamp and turn the image.
RGB tangent normal maps describe shading directions and do not
by themselves define a displacement volume. Surface sculpt uses the same
interpreted image mask.

In **Voxel Paint**, the Brush image section appears above the material
channels. The selected **Projection** (Brush Footprint or View Stencil) scales
each voxel sample's paint, exactly as it scales a voxel Sculpt dab: the
footprint lies across the dab plane with **Brush scale X** and **Image
rotation**, and the stencil masks by view position. **Use image** turns it off
without unloading. It masks the armed channels only, including the built-in
**Surface detail** pattern, depth and size; unarmed bytes and the shape are
untouched, and a sample the image leaves at zero is not written. **Surface
only** and deep paint both honour it, as do symmetry copies, line/spline
strokes, undo/redo and saving. The image is resolved at the voxel spacing, so
choose a fine enough active spacing for its features.

### Custom surface relief in Voxel Paint

**Image usage** in Voxel Paint also paints custom relief without UVs.
**Normal Relief**, **Height Profile** and **Normal and Height** all stamp the
image as height detail on the surface, finer than the voxels. **Relief
strength** sets its depth: white stands a tenth of the brush radius proud at
strength 1. **Invert relief** carves instead. Raising only lifts, carving only
cuts, and black image areas change nothing, so overlapping stamps along a
stroke combine rather than erase each other. **Erase relief** flattens relief
under the round brush. Relief bends the shading normal only; it never moves
geometry. **Mask material channels** decides whether the image also masks any
armed material channels in the same stroke. With no channel armed, a relief
stroke changes nothing else. **Normal Map** usage needs UVs, so here it only
acts as coverage.

How it is stored:

- Relief is a sparse height field in the object's own space, independent of
  the voxel grid. Each cell the surface crosses holds three axis-projected
  8×8 height patches (plus a two-texel border copied from neighbouring
  cells). Its cell size is the voxel size when relief is first painted.
- The renderers read it triplanar, like the built-in detail patterns: the
  viewport, the CPU tracer and both GPU tracers share one shader
  (`src/shaders/surface_relief.glsl`, mirrored by `dcc::ReliefSampler`).
- **Flat strokes over relief paint** tint it rather than replace it: each
  texel moves by what the stroke does to the voxel paint beneath, for the
  armed channels, so a pattern's detail survives a coat of colour.
- **Relief paint.** A cell may also hold paint in the same layout: per
  texel an sRGB colour, roughness, metallic and coverage. Voxel Paint
  strokes write it where a Pattern or a brush image shapes the paint, or
  where the layer already holds paint (so a flat coat covers it), for the
  armed colour, roughness and metallic channels. The renderers lay it over
  the voxel paint by coverage, per pixel, so paint detail no longer needs a
  dense voxel grid; the voxels keep the volumetric paint carving reveals.
  Cells without paint store none. Packed, a tile is 300 slope words and a
  link; a painted cell's 600-word paint block (two words a texel) sits in
  the same tile buffer, and the table names each tile by word offset.
- **Behaviour after other edits.** Relief follows moves, rotation and scaling
  of the object, and survives **Apply Voxel Remesh**, because it is not keyed
  to voxels. Sculpting after painting keeps relief (heights and paint) where
  a stroke moved the surface by under about three quarters of a voxel, so
  light smoothing leaves it. Where a brush, tube or stamp moved the surface
  further, the relief there is cleared in the same undo record, so stale
  detail never floats over new or carved clay; the voxel paint beneath shows,
  softer, not blank.
- A stroke's relief is part of its single undo record, alongside its paint.
- Committing (Tab) adds the relief as a scene layer that the committed
  mesh's vertices name. Projects save each layer (`scene_relief/<n>`) and the
  voxel record's relief (`voxel_relief/<name>`). Reopening does not need the
  original image. Re-entering voxel sculpt restores the relief exactly.
- Baking writes relief into the **normal** and **world normal** maps of the
  object that carries it, whether as the low-poly or as the high-poly source,
  and its paint into **base colour**, **roughness** and **metallic**, laid
  over the voxel paint by coverage as the renderers lay it.

Limitations:

- An image finer than about eight texels per voxel is resampled down to that.
- A projection the surface faces at less than about 0.3 of its normal is not
  written (it contributes under about 2% of the shading). Where a sloping
  surface leaves a cell's layer, that cell's border reads the next layer.
- Relief is shading only (no displacement). The voxel Sculpt alpha remains
  the way to make real geometry from an image.
- The built-in detail pattern bake is unchanged; it still is not baked.

## Follow-up: brush images in Voxel Paint

User-requested follow-up, 2026-11-19. **Implemented 2026-11-19** (not
committed): image coverage of the voxel PBR channels (step 1) and persistent
custom surface relief (step 2), described above. The user chose the surface
relief layer over saved image stamps and a tiling custom pattern.

Validation: `tests/test_surface_relief.cpp` (stamping, union and erase,
borders, undo/redo, encode, packed/CPU parity), `tests/test_voxel_surface_paint.cpp`
(coverage gating and session relief, shape and paint untouched, one undo
record) and `tests/test_gpu_path_trace.cpp` (GPU against CPU relief, for both
GPU tracers). In-app: `scripts/verify_voxel_relief.py` runs a private
headless session and checks a relief stroke, inversion, erase, coverage,
undo/redo, commit, save, reopen and re-entry. On 2026-11-19 the native
Windows validation build passed all 97 non-performance tests, and the script
passed every check.

Stroke latency (2026-11-19, native Windows Release, Xeon W-10885M, BelowNormal
priority; `tests/bench_voxel_relief.cpp`, run by hand as
`dcc_voxel_relief_bench`). Each figure is one `paint_to` event laying one dab
on a 100-voxel sphere with a 256-square ring alpha. It is CPU time only: GPU
upload and drawing are not included. Warm median per dab, in ms, with the
first dab of a fresh stroke in brackets:

| Brush radius (voxels) | Colour + image | Relief raise | Relief, view stencil | Erase relief |
| --- | --- | --- | --- | --- |
| 8 | 0.15 (4.5) | 1.0 (6.7) | 1.0 | 0.7 |
| 16 | 1.0 (8.2) | 3.9 (14) | 4.1 | 3.1 |
| 32 | 3.8 (19) | 19 (44) | 22 | 15 |
| 48 | 8.4 (30) | 37 (61) | 46 | 37 |

The first version took 48, 191, 849 and 1766 ms for a warm relief dab at
these radii. The optimisation kept every check passing:

- Only cells the surface plane crosses are written, and only core texels
  are computed; borders are copied from neighbours.
- Projections the surface hardly faces are skipped.
- Per-cell work and border refresh run in parallel.
- The footprint image sample is precomputed per dab.
- The undo record copies a patch once per stroke.

The largest brushes still miss a 60 Hz frame on relief. The next step would
be contiguous patch storage under a flat hash map; most of the remaining
time is hash-map bookkeeping.

Renderers apply relief before the built-in detail pattern, so all of them
compose the two in the same order. The GPU tracers' `apply_paint` stays one
function: splitting it so an `inout` surface passed through two levels made
the OpenGL walk drop paint (found by the incremental-upload test).

## Impasto comparison and validation

The reference inspected was the local Impasto add-on's
`docs/STENCIL_WORKFLOW.md`, `stencil.py` and GPU brush source. This implementation
matches its coverage-versus-height-profile distinction, separate alpha/grayscale
interpretation, aspect-correct central differences per normalized image UV,
strength/inversion and slope composition with the configured normal. Formwright
also exposes direct normal-map import and linked absolute Height deposition;
Impasto's inspected contract explicitly defers linked Height deposition.

CPU tests cover image interpretation, non-square/resampled gradients, inversion,
composition and 16-bit import. GPU composite tests compare production profile
helpers against the CPU contract. Disposable Windows interaction validation is
in `scripts/verify_paint_brush_images.py`; it checks output channels, unarmed
channels, undo/redo and save/reopen. Its fixtures and application profile must
be private, never a working user project.
