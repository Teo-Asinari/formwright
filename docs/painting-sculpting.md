# Painting, seams, and sculpting

In texture Paint, `7` selects Subsurface weight and `Shift+7` arms that
channel. Weight, radius and scale participate in the current PBR workflow;
paint layers, undo, project saves and texture export retain their channels.
Material Preview and the path tracers have different shading approximations;
see [PBR painting](PBR_PAINTING.md) and [render output](RENDER_OUTPUT.md) for
current controls and renderer limits. Old notes about the initial project
format-5 scalar channel do not describe the current project schema.

The UV work lives in its own mode: `Tab` enters UV Edit, where `I` cycles the
atlas panel and the island overlay comes up with the mode. `Shift+I` shows that
overlay on the model from anywhere, as an overlay rather than a mode. Meshes
without usable UVs report that there is no layout; marking seams does not itself
unwrap the mesh. Unselected edges, including committed seams and generated
boundaries, are black; vertices are black dots and selections are cyan. Live
Seam Path previews remain blue, with green anchor and white hover feedback.

The shelf's **UV DISPLAY** choices color both the atlas and model. **Islands**
assigns distinct hues. **Texel Density** lays a checker through the UVs over
the model (**Checker /UV** squares per UV unit, 32 by default), tinted per
triangle by density against the reference: white at it, blue below, red above,
saturating two octaves off; the atlas shows the tint. **Islands + Density**
multiplies the checker by island hue instead. **Target tex/u = 0**
uses the mesh's area-weighted average; a positive target compares against that
fixed density at the active paint resolution. **Stretch** darkens directional
distortion independently of texel density. Invalid/degenerate mappings are
magenta. Measurements include object and parent scale; changing displays does
not edit UVs. Fine edges and dots fade below resolvable screen spacing.

`Shift+T` lays a texel-density checker over the model, one square per 128 texels
of the resolution the object would be painted at. Even squares mean even
density; a square stretched long is surface getting too few texels along that
direction, which is where paint goes soft. Squares that fall below a pixel fade
to flat grey rather than aliasing. It costs nothing to leave on and is
suppressed during surface sculpting, which keeps its mask in the UV slot.

Choose **Smart UV Project** (`Alt+U`) with a mesh selected for the
deterministic axis-projected chart algorithm. It welds
positions, classifies each triangle by the axis it faces, grows charts across
every welded edge that is not a marked seam, absorbs charts under 16 triangles
into the neighbour they share the most edges with, projects each chart along its
own axis, and shelf-packs the charts into the unit square at one texel density
with a gutter. Marked seams therefore cut the charts rather than being applied
after the fact. It is linear and deterministic, but it is still a per-chart
planar projection rather than a curvature-aware ABF/LSCM unwrap: a chart whose
surface curves back on itself along its axis can overlap itself.

Seam marks automatically save beside the source as `<source filename>.seams.andcc`.
For the default cube the file is `formwright_default.seams.andcc` in the working
directory. Keep this file with the source when moving a session. Recovery checks a
geometry fingerprint so replacing the source does not attach marks to unrelated
geometry. Ctrl+S also includes marks in the project. A failed automatic save is
reported in the viewport status.

Sculpt offers voxel and surface representations. Voxel mode edits a density
field; surface mode edits mesh geometry with optional dynamic topology. D
converts between them. Leaving Sculpt commits the current surface to the scene.
The saved voxel record can restore its field and paint on reentry when the
object still matches; geometry or transform changes can require conversion.
Pivot rebasing can round the transform slightly on commit; those rounding
differences preserve the saved grid and exact paint on reentry. The disposable
session check is `scripts/verify_voxel_paint_reentry.py`.
Entering/leaving without edits retains the original mesh and UVs.

The dedicated voxel **Paint tool** defaults to **Surface only**. It paints
the thin band of voxel samples needed to shade front-facing surfaces,
including outside interpolation samples. Brush width does not increase the
band's thickness. A cached surface index skips the solid interior and updates
locally after geometry edits; paint alone recolors affected display chunks.
Turn **Surface only** off to expose **Depth (brush radii)** and soak paint into
the object for later carving. Existing interior paint is preserved in either
mode. **Sculpt with this material** and the sculpt brushes keep their original
volumetric behavior.

The procedural material library reaches voxel Paint two ways:
- **From the Material menu:** it lists each library material as
  "Library: …", its sphere and swatch showing the average colour, roughness
  and metallic computed from the graph. Picking one selects it as the
  **Pattern** below, so it paints the material itself, not that average;
  picking a flat material clears the pattern. The menu's previews are
  128-pixel spheres, drawn from one texture.
- **Pattern:** paints the material itself. Each stroke reads the graph
  triplanar in the object's own space (`dcc::PaintPattern`). Its colour,
  roughness and metallic go into the armed channels per voxel. Its height is
  laid as custom surface relief, finer than the voxels, centred on the
  surface (the pattern's heights less their mean, so bumps go both ways and
  a patterned stretch meets plain paint without a step) and blended into the
  surface at the brush rim as the colour is. Its colour, roughness and metallic also go into the
  relief as paint at eight texels a voxel, drawn over the voxel paint per
  pixel, so a pattern stays sharp on a coarse grid.
- **Pattern size** is one tile as a fraction of the object's largest side.
- **Pattern height** turns the relief on or off: off, a pattern lays only
  its colour, roughness and metallic -- a material's look with no bumps.
  Each of those three follows its channel switch as well.
- **Pattern relief** sets the depth; 0 leaves the relief alone.
- Neither colour nor relief detail is limited by the voxel size: both go in
  at eight texels a voxel. The voxel paint underneath is what carving reveals.
- A flat colour stroke over relief paint tints it: each texel moves by what
  the stroke does to the voxel paint beneath, for the armed channels, so a
  pattern's detail survives the coat.

In both sculpt modes, `-` / `=` (**Preview coarser/finer voxels**) and
`Ctrl+[` / `Ctrl+]` adjust only the prospective voxel size. The preview
visualizer shows that spacing; geometry, paint, and undo history stay intact.
**Apply Voxel Remesh** (`Ctrl+R`) explicitly rebuilds the active voxel grid.
The panel shows active versus prospective size, padded working cells, and
paint-transfer limits. Heavy estimates need a second confirmation. More than
64 million padded working cells is refused before allocating the replacement.

Voxel paint is transferred throughout its original volume, including paint
below the surface. Refinement fills the old cell footprints; coarsening
averages overlapping samples and preserves categorical surface-detail patterns.
Unpainted space remains sparse. Transfer is limited to one million output
samples and eight million source/target overlaps; failure keeps the old grid
and paint. A remesh is one undo step: Ctrl+Z restores the exact previous grid,
paint and brush bounds, and earlier strokes remain undoable. Coarsening can
merge fine color detail; undo retains the original samples.

In Surface Sculpt, **Remesh voxel size** also controls conversion into Voxel
Sculpt (`D`). The prospective size can go beyond the old 384-cell ceiling;
execution remains subject to the workload limit. The voxel sculpt/paint brush
minimum is 0.75 of the **active** cell size and follows applied remeshes and
undo/redo, rather than the uncommitted preview.

The Add default strength is 0.025. Stroke centers follow the surface before the
stroke started, and spacing is a fraction of brush radius. Holding the pointer
still no longer makes dabs chase their own deposits toward the camera. Release and
start another stroke to build up the same spot further.

During Sculpt the source mesh is hidden. Selection wireframes appear only in Edit,
not over the sculpt or paint brush. Explicit Wireframe shading remains available.

The extracted surface uses surface nets, with each quad triangulated along
the better-shaped diagonal. It can still contain uneven or thin triangles
and is not production quad retopology. A changed sculpt also has no UV unwrap. Texture painting uses UV maps; voxel color painting, UV
transfer from the original mesh, and production retopology are not implemented by
these changes.

Surface brushes are available in the **B** palette, Tool panel and command search.
**Elastic Grab** pulls a broad region with elastic falloff over four brush radii;
ordinary Grab refines its initial grip before moving it when dynamic topology is
on. Clay Strips subtraction limits each dab's cut depth on curved forms, and its
whole square footprint receives refinement.

Voxel **Tube** follows a stabilized path with a translucent preview of the pending
shape, including its end caps. **Smoothing (seconds)** in the Tool panel adjusts
the trailing response. The tube follows the path the pointer actually took between
frames, in steps shorter than its radius, so a fast stroke on a slow frame stays
a curve rather than a chain of straight chords. Thickness stays constant unless **Pressure size**
(**0**) is enabled. Pressure taper has a 35% minimum radius and changes gradually
along the stroke to avoid swollen ends followed by narrow tips. A tube joins the
clay beneath it with a small rounded fillet (about a third of its radius), so
the crease where it meets the form is smooth rather than a voxel staircase;
the segments of one stroke still meet exactly, so the tube never beads.

To unwrap from a seam path, finish marking with **E**, then press **U** or
choose **Strict Seam Unwrap**. It cuts exactly at marked seams and existing
open boundaries, unfolds conformally, and packs without extra cuts. Patches
must be manifold disks; insufficient cuts or invalid/folded results report an
error and preserve the existing layout. **Smart UV Project** (`Alt+U`) and
**Auto Chart Unwrap** (`Shift+U`, xatlas) are explicit automatic alternatives.
Both can add cuts; xatlas only constrains seam-separated face regions.
**Fewer-Islands Unwrap** (UV shelf, the right-click menu or the palette)
merges automatic charts into far fewer islands at a little stretch; it asks
whether the shape is smooth (charts start from Smart UV Project's: fewest
islands, quickest), bumpy (from xatlas's), or to try both and keep the one
with fewer islands. Strict, xatlas and Fewer-Islands jobs run in the
background and Escape cancels them.

**Export for Engine** (File menu or the palette) is the voxel-first way out:
one action from a painted sculpt to a textured glTF. It decimates the
selected object to a triangle budget, unwraps it with Fewer-Islands Unwrap
(asking smooth, bumpy or both), bakes base colour, roughness, metallic and
normals from the full object -- voxel paint and relief included -- into
maps, and writes a `.glb`: the mesh in the object's own local space under
one node posed as the object is in the scene (moved, turned and scaled as
it stands, its parent's pose folded in). Nothing in the scene changes;
Escape cancels.
The dialog chooses the budget (5k, 20k, 50k or 100k triangles; `T` cycles)
and the maps' size (1K, 2K or 4K; `X` cycles), 20k and 2K to start, kept for
the session. The same row offers a texel density instead -- 256, 512 or
1024 texels per metre, a file unit read as a metre -- and the job picks the
size: density times the square root of the decimated mesh's area over the
share of the atlas its islands fill, rounded up to a power of two, from 256
to 4096. The report gives what that achieves, "2048 px maps for 512 px/m
(679 px/m)"; past 4096 it says "capped". A 1 m cube gets 1024 at 256/m,
2048 at 512/m, and 4096 (872 px/m, capped) at 1024/m.

The export also bakes ambient occlusion and height. AO goes into the glTF
as its occlusion map, in the red of the metallic-roughness image (the ORM
layout engines expect). glTF has no height slot, so height goes beside the
file as a 16-bit `<name>_height.png`: 0.5 is the exported surface, 0 and 1
the bake cage's reach inward and outward. The glTF's root `extras` names it,
for a script to find: `{"formwright": {"height": {"uri": ..., "midlevel":
0.5, "range": ...}}}`, `range` being that reach in the file's units. AO's
rays are most of the time: on a 416k-triangle sculpt at 20k and 2K the
export takes about 29 s (a Game-Ready Copy, which bakes neither, about
8 s).

**Game-Ready Copy** (File menu or the palette) runs the same steps but,
instead of writing a file, adds the result to the scene as
`<name>_game`: a new object beside the original, with the same transform
and parent, carrying the baked maps. The original is left as it was, and
`Ctrl+Z` removes the copy. Press `P` to paint it: the Base layer starts from
the baked colour, roughness, metallic and normals, so painting adds to the
bake rather than replacing it. If the copy finishes while you are in
Sculpt, Paint, Retopo or Edit, it waits until you leave that mode.

Running it again on a sculpt that already has a `<name>_game` **refreshes**
that copy in place -- same object, name and parent, new mesh and maps, back
on the sculpt -- so a copy follows later sculpting; one `Ctrl+Z` restores the
previous copy's mesh. The copy's paint layers are carried onto the new UVs:
each new texel is traced to the same spot on the old copy (both are
decimations of the sculpt, in its own frame) and takes what the layers had
there. On Base, which Paint seeded from the copy's bake, the new bake shows
wherever Base was left as seeded, and strokes painted on Base stay. For
that a copy keeps its original bake with its stack (the project's
`paint.seed` block). A stack saved before that has none, and is compared
with the copy's maps instead, which usually already hold its published
paint: there strokes on Base can give way to the new bake, while layers
above Base still carry. A copy open in Paint has its session closed by the refresh;
P opens the carried stack. The carrying runs on the copy's worker, after
the bake (about 1.3 s more for two 2K layers); paint the copy while it runs
and the refresh carries again as it lands, on the main thread, so the new
strokes come too. `Ctrl+Z` brings back the old mesh but not the old
layers.

Glowing voxel paint bakes too: where the sculpt emits, the copy gets an
emission map, and the glTF export carries it. A glow brighter than 1 keeps
its hue: the map is divided by its brightest value, which becomes the
copy's emission strength (`KHR_materials_emissive_strength` in glTF), and
the report gives it as "emission baked (strength 4.7)". The strength is one
number for the whole copy, so a dim glow beside a very bright one keeps
fewer of the map's 8-bit steps.
Painting a copy, its smart masks -- AO, curvature, cavity and the rest --
come from the sculpt it was made from, the full detail, rather than from
the copy's own triangles; a saved or chosen bake source still wins.

Paint seeds its Base layer from every map an object already has, not only
its colour, so entering Paint never flattens an imported or baked
roughness, metallic, normal, height or emission map.

Surface dynamic topology defaults to an edge length of **0.5 × brush radius**.
Click **x Radius**, **Edge length**, or **Pixels** to enter a number directly;
Enter applies it and Escape cancels. Relative detail accepts 0.01–1.0 times
the radius; smaller values produce finer topology.

Voxel **Stamp** shows the stamp in the clay while dragging, rewritten as
often as its size allows. A cone stands on the surface, point outward.
**Blend** (0-1, default 0.15) is how far the stamp blends into the clay, as a
share of its size: the join becomes a rounded fillet (a carve gets a rounded
rim), so a horn or an ear grows out of the form. 0 keeps a hard crease.
Changing it reshapes a live stamp at once; saved stamps blend the same way.
**Scale** sets its size
multiplier and **Rotation** sets its turn in degrees. Ctrl subtracts. With
**Adjust, then Enter** enabled, release keeps the stamp live; handles move,
turn and resize each axis independently, and Shift resizes uniformly.
Right-drag resizes the whole stamp (right grows, left shrinks), with the clay
following. Its outline fades once the clay shows it, so the handles stand
out. Enter applies one undoable stamp; Escape or a right click cancels. Clicking elsewhere
applies it and starts the next stamp. Disable **Adjust, then Enter** to apply
on release. Dragging evaluates the live geometry and its armed PBR channels;
handle drags replace that preview as they go. Enter retains
it as one geometry-and-material undo record; cancelling restores both exactly.

The Stamp Tool panel always exposes material selection and channel choices.
Choosing a material enables **Sculpt with this material**; disarm channels to
preserve them, or turn that switch off for geometry alone. Added clay carries
base color, roughness, metallic, emission, subsurface and optional surface detail.
Subtractive stamps reveal the existing interior material. The material picker
uses cached studio-lit sphere thumbnails for base color, roughness, metalness
and emission. These are approximate previews, without scene lighting,
subsurface transport, textures or procedural detail evaluation.

Choose **Save sculpt as stamp** to capture the current voxel object's complete
shape. Apply/cancel a live stamp and finish a stroke first. **Stamp library**
(or the selected stamp's name) opens the library panel: a thumbnail of every
saved and imported stamp, folder chips (All and each subfolder of the stamps
folder) and a search field that takes whatever you type while it is open.
Click a thumbnail to stamp it, or press Enter for the first match; Escape
clears the search, then closes the panel. Organise the library by making
subfolders in the stamps folder and moving `.gvs` files into them; the panel
lists them afresh each time it opens.

**Licences and credits.** Each stamp has a `<name>.credit` text file beside
its `.gvs` (`title:`, `author:`, `licence:`, `url:`, `source:` lines; edit it
by hand if you like). Importing a part fills it from the licence, readme or
credits files beside the part or up to two folders above, as Kenney,
Quaternius, Poly Haven and Sketchfab downloads ship them: Sketchfab's
`license.txt` gives title, author, source and licence; others give at least
the licence. Stamps saved from your own sculpts are "Own work". Each
thumbnail carries a badge -- green for CC0 or your own, blue for a licence
that asks for credit, amber for non-commercial or unknown -- and clicking it
steps the licence (Unknown, Own work, CC0, CC BY, BY-SA, BY-NC, BY-NC-SA).
The panel shows the chosen stamp's credit. A project remembers the library
stamps it applied: the panel says how many need crediting, **Copy credits**
puts the lines on the clipboard, and every glTF export writes them beside
the file as `<name>.credits.txt`. A credit stays recorded after the stamp is
undone, so a project errs toward over-crediting. Capture preserves aspect ratio
and its longest dimension follows the placement size. A saved stamp stands
on the surface: its own up (+Y) along the normal, its base sunk a tenth of its
reach below its centre, so a part grows out of the form instead of
straddling it. It is
a geometry snapshot: the material comes from the current channels, allowing the
same shape to be stamped with many finishes. Primitive buttons or keys 1–5 return
to primitives. Saved stamps support surface/grid alignment, independent axis
scaling, symmetry, Ctrl subtraction, live cancellation, undo and redo.

**Import part as stamp...** turns a kitbash part (a horn, an ear, a tooth from a
downloaded kit) into a stamp straight from a glTF, OBJ or `.blend` file: every
visible mesh in the file, voxelized so its longest side spans 128 voxels, is
added to the library under the file's name and chosen. Dropping such a file on
the view while the Stamp tool is active does the same, instead of opening it
in place of the scene. Model the part with +Y as the way it should point out
of the surface. Stamps are stored as `.gvs`
files in the `stamps` folder beside application settings (`~/.config/formwright`
on Linux, `%LOCALAPPDATA%/Formwright` on Windows), available across projects and
launches. A library holds up to 4,096 stamps, read from disk only when first
used; the panel shows up to 240 at a time, so narrow by folder or search. Each
stamp is at most one million active samples and 60,000 occupied bricks; larger shapes need coarser remeshing before capture. A failed disk save
keeps the stamp for the session and reports it. The library is local to the
installation and is not embedded in project files; applied geometry and paint
are saved normally. While dragging, custom stamps show a box wire guide.
No online asset downloader is included.

Agent properties: `sculpt.save_stamp` captures, `sculpt.stamp_asset` chooses
`primitive` or a saved name slug (for example `stamp_1`). `paint.material` chooses the material, and
`voxel_paint.clay` controls carrying it on newly added clay.

**Align: world grid** keeps the world's axes rather than the hit surface's
frame, and snaps position/size to a zoom-dependent step. Typing the step fixes
it; turns snap to 15°. The Tool panel exposes all these choices.

For repeatable CPU timings, build and run `dcc_sculpt_tools_bench` in an optimized
build (`dcc_sculpt_tools_bench 0.15` keeps the former relative detail for a matched
comparison). It measures primitive writes, voxel Add/Clay Add/Clay Strips with
chunk refresh, and surface Draw/Clay/Clay Strips with chunk refresh on four workers.
The separate `sculpt.frame_budget` and `surface.frame_budget` tests cover larger
interactive workloads. Run timing checks without concurrent builds or tests.

New sculpt meshes default to **96 voxels across their longest world-space
bound**, so voxel size scales with the mesh rather than its import units or
triangle count. Automatic sizing is refreshed from the current surface bounds
when switching to voxels; a finer setting from another object does not carry
over. This starts a cube-shaped mesh below one million bounding cells. The
voxel brush starts at 10 cells in radius; its work is local to touched chunks.
Typed voxel sizes and finer/coarser controls override automatic sizing for the
current mesh. Finer sizes can cost more, and small features can disappear at
the default; use the remesh advice and adjust density when detail requires it.
This is a conservative workload default, not a frame-time guarantee on every
machine.

Sculpt commits preserve the local transform matrix when edited geometry changes
the bounds pivot, including affected ancestors. Geometry and transform
compensation undo/redo together, including after another empty sculpt session.
Committed edits keep the project marked unsaved until a successful save.


### Voxel cell-size view

In voxel Sculpt mode, **Show Voxel Size** in the Tool panel and **View → Show
voxel size** toggle the same overlay as `Ctrl+Shift+R`. Sample voxel boxes at
the volume bounds and three grid planes show the active volume's actual cell
spacing. Applied remeshes update it automatically; preview-size changes do not. Directions requiring
more than 129 grid lines are omitted; sample cells remain at their true size.
The view stays separate from **Show Remesh Preview** and is
hidden outside voxel Sculpt. Toggling it does not change density or geometry.
The detailed tool readout distinguishes active spacing from the remesh size.
Rendered/input coverage is in `scripts/verify_voxel_size_view.py`.

### Regular texture Paint coverage cache

Regular `P` painting uses a cached conservative triangle/UV query after its first
landed flush, with exact GPU coverage as fallback. The cache reduces repeated
readback stalls while preserving rasterized paint and undo tile coverage.
Geometry changes rebuild it; entering Paint on dense geometry has a build cost.
See measurements.

## Image alpha relief

The **Brush image** section in the regular Paint tab (Properties) selects Coverage,
Normal Relief, Height Profile, Normal and Height, or an RGB Normal Map. Images
can follow each dab or stay fixed as a viewport stencil. Grayscale and image
alpha are separate interpretations; strength, inversion, projection and preview
are adjustable. Voxel sculpt can use the shared grayscale alpha to shape actual
geometry. In voxel Paint the same image masks the armed channels, or stamps
custom surface relief without UVs. Relief dabs take about 1 ms at radius 8,
19 ms at 32 and 37 ms at the 48-voxel maximum (measured 2026-11-19). See
[brush images](BRUSH_IMAGES.md) for channel, height-blending, precision,
persistence and latency details.
