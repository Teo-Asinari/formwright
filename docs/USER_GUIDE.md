# Formwright user guide

The full reference to the viewport, its modes and tools. New to Formwright?
Start with the [quick start](../README.md#quick-start). Every action is also
listed in the [keyboard reference](KEYBOARD_SHORTCUTS.md), and `Ctrl+P` finds
any command by name.

## The viewport

A new session starts with a default cube, drawn with real-time PBR shading.
When it was started without a file, a **welcome card** follows the splash:
**Sculpt in clay** turns the cube into voxel clay, **Open a model or
project...** opens a file, and up to five recent files reopen with a click.
**Take the quick tour** starts the quick-start tutorial (also in Help):
a card at the bottom of the window walks through eight steps (orbit, enter
Sculpt, three strokes, paint a voxel material, finish the sculpt,
Game-Ready Copy, texture paint the copy, arm another PBR channel) and moves on by itself as each is done. **Skip step** and **End
tutorial** are its only controls; it never takes the keyboard.
Escape, a click outside or any other key dismisses it, and **Don't show this
at startup** turns it off (delete `welcome_off.txt` in
`%LOCALAPPDATA%\Formwright` to bring it back).
The interface is dark: a near-black canvas (`#0A0A0A`), grey panels, light
text, and a blue accent (`#7AA2F7`) for selection. Orange and red are kept
for errors. Startup shows a branded sculpt splash,
then opens farther from the default cube in a higher three-quarter view. The
ground grid lies on the horizontal plane. User-facing axes follow Blender's
Z-up convention; internal scene coordinates remain Y-up. On Windows the native
title bar and border use the same charcoal chrome. Middle-drag orbits
and Shift+middle-drag pans, as in Blender; left-drag also orbits outside paint
mode, and right-drag or Shift+left-drag pans -- except in sculpt and paint,
where right-drag sizes the brush as in 3D-Coat: across for the radius, up and
down for strength (opacity in paint), the ring holding still where the drag
began. Use the mouse wheel to
zoom, and press `Ctrl+Q` to exit -- leaving with unsaved paint or an unexported
sculpt asks first, in a panel the viewport draws itself rather than one the
window system does. Escape peels one layer of state per press -- a placed
stroke, a live stamp, the seam tool, a console, the picker, the outliner -- and
does nothing once there is none left. It does not quit: that put the end of a
session one stray keypress away, and silently whenever the work was saved. `Shift+G` toggles the ground grid, and `-`/`=`
adjust exposure. `Shift+Tab` opens a vim-style object outliner with collection arrows, type icons,
and eye/camera visibility. `j`/`k` move, `Ctrl+f`/`Ctrl+b` page, `H`/`M`/`L`
jump in the visible list, `h`/`l` fold, `f` flashes the selected object,
Home/`G` first/last (plain `g` stays Grab), `/` find, Enter frames. Numpad `1/3/7` (with Ctrl for
opposites) and `2/4/6/8` orbit like Blender; `5` toggles ortho; `.` frames.

## Visible workspace

**Simple and Full interface.** View > Simple Interface hides what a
newcomer does not need yet: the outliner, the Object and Render menus, the
World editor, UV Edit, Shading and Retopo in the mode menu, Export OBJ, and
the Object, World and Render tabs of Properties. Every key still works.
View > Full Interface restores everything. The public edition starts in
Simple; the choice is remembered in `simple_ui.txt` in
`%LOCALAPPDATA%\Formwright`.

File, Edit, Add, Object, View, Render and Help menus expose common actions
with their shortcuts. The mode dropdown, contextual tool shelf and editable
tool settings work with a mouse. Properties has Object, Tool, Material,
World and Render tabs; transform and tool numbers drag or accept typed values.
Right-click opens contextual actions; right-drag keeps navigation and brush
adjustment. View can hide or restore the shelf, properties and outliner. Drag the inner
edge of the Outliner or UV tool shelf to resize it; Escape cancels a drag.
View > Reset Panel Widths restores the defaults. Widths persist between normal
application runs. Unwrap choices are also searchable with Ctrl+P.
A shared glass header and aligned panels keep the Outliner, tools and
Properties in one visual system. The Outliner's Find button filters by name;
panel chrome uses the Lookdev glass settings; controls are flat with hover
outlines, and only selected Outliner items keep raised glass.

## Modes and overlays

The dropdown at the top of the viewport offers Object, UV Edit, Sculpt,
Paint, and Shading; Sculpt can use voxels or a surface. Choosing a mode and
invoking it through `Ctrl+P` use the same commands as the keyboard. `Tab` toggles Object and **UV Edit**, and from Sculpt or Paint
it returns to Object --
committing the sculpt on the way out, and putting the brush down while keeping
the paint session, its layers and its undo history. `Y` enters and leaves
Sculpt, `P` enters and leaves Paint. The status bar and the readout panel both
name the current mode, and the tool running inside it separately.

In Object mode, hold Ctrl during `G` / `R` / `S` to snap translation to the
world grid, rotation to 15°, and scale to tenths. Tab toggles persistent snapping
for the active transform. During a move, `F` lands the part on the surface under
the pointer; `N` toggles alignment to that surface's normal. The selected
object's handles, in darkened axis colours that lighten under the pointer,
expose the same
operations: cones move along an axis, quarter arcs rotate, the cube past each
arrow scales an axis, squares between two axes scale a plane, the centre cube
scales uniformly and the ring round it moves freely. `Ctrl+Shift+G` toggles
these handles.

**Apply** (`Ctrl+A` for all, or Object menu and right-click: All, Rotation &
Scale, Scale, Location) bakes that part of each selected mesh's transform
into its vertices, as Blender's Apply does: the object stays where it is and
its transform reads clean. UVs, material slots, face sets and voxel paint go
with the vertices, children keep their places, and it is one undo step. An
object with relief paint (kept in its own space) is refused until that is
baked or cleared.

**Object → Mirror** mirrors the selection across X, Y or Z, or **Mirror
Copy** duplicates it and mirrors the copy, for the other half of a symmetric
model. Selected collections take their members along, and children follow
their parents. The last row switches the plane between the selection's centre
and the world origin. Each mesh is reflected in its own space and re-posed, so
its transform stays clean (no negative scale) and its faces point outward;
voxel paint on the vertices goes with them, and it is one undo step. A stored
voxel sculpt of a mirrored mesh is dropped, so sculpting it again revoxelizes
the mirrored shape; relief paint is refused, as Apply refuses it.

With several objects selected, **Object → Join** or the right-click menu
provides `Ctrl+J` (mesh join), `Ctrl+Shift+J` (voxel join, entering voxel Sculpt),
and `Ctrl+Alt+J` (carve the others from the active object). Each is one undo
step and uses the active object's material. The Outliner forwards these
shortcuts, and a paint session kept after leaving Paint does not take them
(its layer keys on the same chords need the brush on). Voxel joins keep the
finest detail any part has, within 300³ cells, and Ctrl+Z in the sculpt they
open, with no stroke left, takes the join back. Voxel sculpts keep their
voxels through moves, turns and even scales of the object between sessions
([Voxel sculpting](VOXEL_SCULPTING.md)). See [Viewport UX](VIEWPORT_UX.md) for interaction details.

UV Edit owns everything about the unwrap: the seam tools, **Strict Seam
Unwrap** (`U`), **Smart UV Project** (`Alt+U`), **Auto Chart Unwrap** (`Shift+U`),
**Fewer-Islands Unwrap** (asks smooth, bumpy or both; **Export for Engine**
in the File menu uses it to decimate, unwrap, bake and write glTF in one
action; **Game-Ready Copy** does the same but adds the result to the scene
beside the original, ready to paint), the
island overlay on the model, and the atlas. All of it opens with the mode and
closes with it, so the atlas can no longer follow the pointer into a sculpt or
a paint session, which is what it used to do. `E` starts and stops **Seam
Path**; `Ctrl+Alt+E` jumps into the mode and that tool together from anywhere.
`Esc` peels one layer of state per press, innermost first, so it ends a tool
before it ends the mode.

Inside the mode, `I` cycles the atlas -- off, docked, nearly full-window. Drag
the docked panel's title bar to move it and its bottom-right grip to resize it;
double-click the title bar to put it back. A
click selects an island; Shift+click adds or removes islands, `A` selects
all and `Alt+A` clears selection. `G` moves, `R` turns and `S` scales the
selection around a shared pivot, with typed values and one `Ctrl+Z` per edit;
the handles do the same with the pointer. See the
[UV controls](UV_ATLAS_NOTES.md#uv-selection-and-transform-controls) for
constraints, snapping, precision and cancellation. The wheel zooms about the
cursor to 64x, a drag pans, `Home` resets the view, and none of the three reaches the camera behind the panel. Outside the
mode `Shift+I` still shows the island overlay on the model, which is an overlay
and not a mode, as are `B` for bounds, `Z` for shading and `Shift+Tab` for the
outliner.

The UV tool shelf's **UV DISPLAY** section offers **Islands**, **Texel Density**,
**Islands + Density** and **Stretch**. **Texel Density** lays a checker through
the UVs over the model: even squares are even density, and each square is tinted
by how far its triangle sits from the reference density -- white at it, blue
below, red above, saturating at 4x. The atlas shows the same tint. **Islands +
Density** puts the checker over each island's hue instead, so colour says which
island and square size says density. **Checker /UV** sets squares per UV unit
(32 by default: one square per 32 texels of a 1024 texture). Density uses the
mesh average unless **Target tex/u** is positive; object scale and the active
paint resolution are included. In **Stretch**, darker triangles have more
directional distortion. Invalid mappings are magenta. Unselected edges are black
and
vertices are black dots; selected elements are cyan. Zoom in to resolve dense
edges and dots. These displays do not change UVs.

**Tuning the look.** The viewport reads `theme.json` from its theme folder
(`%LOCALAPPDATA%\Formwright` on Windows, `~/.config/formwright` elsewhere, or
`$FORMWRIGHT_THEME_DIR`) and re-reads it within half a second of every save:
the loading card's backdrop, card colour, glass, blur, bevel, rim, shadow and
sizes; the selection outline's colour, width and opacity; the UV island
palette. Keys left out keep their defaults, and `theme.default.json`, written
there at every start, lists them all. `glass_card.frag` in the same folder
replaces the card's fragment shader the same way (`glass_card.default.frag`
is the built-in one); a file that does not compile leaves the last good
shader running and shows the compiler's message.

**Lookdev** (`F11` or `Ctrl+Shift+L`) shows one element at a time -- the
loading card; the interface (panel frosting, corner roundness, and every
palette colour: text, hints, accent, highlight, selection, background); the
viewport's grid and axes; the selection outline; the UV island tints --
beside a slider
for every value it reads. `Tab` switches element; up/down picks a row and
left/right (or a drag) changes it, live, with `theme.json` saved a moment
later. `Shift+1`..`4` stores the look in a slot and `1`..`4` brings it back,
for flipping between variants. `C` writes `lookdev_capture.png` and
`lookdev_capture.json` to the theme folder, which is how a look is handed
to someone helping with it; they can write slots straight back. `P` moves
the panel to the other side and `H` hides it, to see what it covers.

The **Liquid glass** element controls the optional smoked-glass panels.
Their background is prefiltered and diffusely blurred; the blurred light stays
color-aligned, and edge bending/dispersion fade with frost. Defaults use full
frost and zero color fringe. Saved themes also use the revised optics. It tunes: frost, blur radius (how wide the blur behind
frosted and liquid panels spreads, 1 to 4 times the original), edge bend and depth (the panel bends the view behind
it most at its rim), colour fringe, adapting to bright backgrounds, a glint
on the edge facing the pointer, edge line, bevel and shadow. The top of
the Lookdev panel shows frame time, frame rate, the worst recent frame and
the GPU time of the scene and of the UI, with a graph of the last two
seconds against the 60 and 30 fps lines.

The **Logo** element shows the logo large and at every size it is used, on
dark and on light. A design is a shader in `logos/` in the theme folder
(`logos/*.frag`, plus the built-in Formwright mark): it defines
`vec4 logo(vec2 p)` and declares its tunable values with
`// @param name lo hi default "Label" "Help"` and
`// @colour name #RRGGBB "Label" "Help"` lines, which become its sliders.
`[` and `]` step through the designs, re-read as soon as a file changes;
`E` exports the current one as a 512 px PNG and a 16-256 px ICO to
`logo_export/`. In this element the slots hold logo settings.

`Shift+T` lays a **texel-density checker** over the model, which is how one
sees what an unwrap actually bought. The squares are cut in UV space at one
square per 128 texels of the resolution the object would be painted at, so a
square that reads even and square is surface getting its fair share; one
stretched long is surface spending too few texels along that direction, and
paint there will look soft however carefully it is applied. It replaces the
base colour while it is on, so nothing already painted can be mistaken for the
measurement, and it reads the same UVs painting reads, so what it shows is what
a stroke will get. The squares are box-filtered, so where they fall below a
pixel they fade to flat grey rather than aliasing into a moire that would read
as density variation that is not there. Surface sculpting keeps its mask in the
UV slot and has no real UVs to measure, so the checker stays off there.

| key | action |
| --- | --- |
| `Tab` | Object ↔ UV Edit; from Sculpt or Paint, back to Object |
| `Y` | enter / leave surface Sculpt (committing on the way out) |
| `A` | Sculpt: load an image as the brush alpha |
| `N` | Sculpt: load a screen-space stencil (`Shift+N` hides it; `Alt+G`/`R`/`S` place it) |
| `D` | in Sculpt: switch surface ↔ voxels; masks/Pose survive the round trip |
| `V` / `Ctrl` tap | in Sculpt: switch between add and subtract |
| `P` | enter / leave Paint, from Sculpt too |
| `U` | Strict Seam Unwrap: cut only marked seams and existing boundaries; each patch must be a disk |
| `Alt+U` | Smart UV Project: automatic axis-projected charts |
| `Shift+U` | Auto Chart Unwrap: xatlas may add cuts; seam-separated regions constrain it (Esc cancels) |
| `E` | UV Edit: start / stop the Seam Path tool |
| `Ctrl+Alt+E` | enter UV Edit and the Seam Path tool from anywhere |
| `I` | UV Edit: cycle the atlas -- off, docked, large |
| `G` / `R` / `S` | UV Edit: move, turn, scale the selected island |
| `Home` | UV Edit: reset the atlas view |
| `F11` / `Ctrl+Shift+L` | Lookdev: tune the look element by element with sliders (see *Tuning the look*) |
| `Shift+A` | add a mesh, empty, collection, light or camera |
| `Numpad 0` | view through the selected camera; press again to return |
| `Numpad +` / `Numpad -` | zoom in / zoom out |
| `F3`, then `K` | [Planar Cut](PLANAR_CUT.md): drag a line, Enter splits into two capped meshes; Esc cancels, C toggles caps, X/Y/Z constrains the normal |
| `F3` | mesh edit. `1`/`2`/`3` vertices, edges, or faces; click or drag to select; `P` splits the selection into a new mesh |
| `/` (Sculpt) | show only the mesh being sculpted, centred; again to bring the rest back. View only: nothing is hidden in the file |
| `F2` / double-click | rename the outliner's selected object in place |
| drag a row | move it between rows or into a collection; `Ctrl+Z` undoes, `Esc` cancels |
| `[` / `]` | move the outliner selection among its siblings |
| `Ctrl+M` | parent the selection to a collection, or to the scene root |
| `Ctrl+P` | command palette: type a name, Enter runs it (`:` also opens it) |
| `Ctrl+Shift+S` | save the project as a new `.andcc` (in paint, export PNGs) |
| `X` | delete the selection, after a confirm |
| `F9` | adjust the primitive that was added last |
| `Shift+I` | UV island overlay on the model (an overlay, not a mode) |
| `Shift+T` | texel-density checker on the model |
| `Shift+Tab` | show / hide the outliner |
| `Esc` | close the innermost thing that is open |

## Adding and deleting objects

`Shift+A` opens the add console. It can add meshes, empties, collections,
point lights, and cameras. A light is created at the current look-at point; a
camera records the current view. Both are drawn in the viewport: a light shows
its colour, and a spot or directional light shows where it points; a camera
shows its frustum. Click one to select it. The settings panel lists type or
lens, power or field of view, and colour; it shows as soon as a light or
camera is selected but takes no keys, so `j`/`k` go on through the outliner
past it. `F9` gives it the keys: `j`/`k` pick a field, `,`/`.` nudge it, and
Enter types a number. Escape cancels a typed value first; Escape again or
`F9` dismisses the panel and returns navigation to the outliner, as does
moving the selection. `G` moves it and `R` aims it. `Numpad 0` looks
through the selected camera, using that camera's lens, and press it again to
return to the previous view. While that view is on, `Numpad +` and `Numpad -`
zoom the camera; otherwise they zoom the free view, the same way the wheel
does. **Mesh** offers nine parametric primitives --
Plane, Cube, Circle, UV Sphere, Ico Sphere, Cylinder, Cone, Torus, Grid --
built by `dcc::build_primitive` in `include/dcc/primitives.hpp`. Every
generator emits positions, normals **and UVs**, because a mesh with no UVs
cannot be texture painted at all, and a primitive that arrives unpaintable is
useless for half of what the viewport is for. The generators are pure and
dependency-free, so they are tested directly: `mesh.primitives` checks index
bounds, finite positions, unit normals, UVs inside the unit square, that no
triangle is degenerate, and that every solid is a closed surface.

`F9` opens **adjust last operation**, Blender's. It lists exactly the
parameters the primitive actually reads -- a torus offers major and minor
radius, segments and tube segments; a cube offers only size -- and editing one
regenerates the mesh in place. `j`/`k` pick a field, `,`/`.` change it,
`Shift` makes the step fine, `Esc` closes. Real-valued fields step
multiplicatively because they are sizes: a fixed step that suits a radius of 50
is useless at 0.1. The parameters live with the panel rather than on the
object, so nothing is stored per object and the `.andmesh` format is untouched;
the price is that the panel edits only the most recent add.

`X` deletes the selection and everything under it, after a confirm whose
destructive choice is the only red text in that console. Both add and delete
are **transactional**: an add commits `CreateObject` and a delete commits
`DeleteObject`, so `Ctrl+Z` takes either back, both reach the journal, and an
agent tailing that journal sees them. Before this, a viewport-side add wrote
straight into the display scene -- no `ObjectId`, no undo, nothing journalled,
and therefore nothing that could be deleted, because a delete needs exactly
that ID. Geometry still stays display-side: only object identity crosses into
the transactional document, so a large scene is never duplicated into it.

A deleted object keeps its display slot -- draw ranges and parent indices are
baked offsets into shared arrays -- but it is not drawn, gets no outliner row,
and is not counted in the outliner header.

`F2` renames the selected object in place in the outliner. The field owns the
keyboard while it is open, the way the colour picker's typed field does, so the
outliner's own `j`/`k` cannot steal it; `Enter` commits, `Esc` abandons. A
rename commits a `RenameObject` transaction, so `Ctrl+Z` takes it back and the
journal carries it. Leading and trailing spaces are trimmed and an empty name is
refused, because a blank row is indistinguishable from an unnamed one and the
core rejects it anyway. Project and current preview snapshots store the
transactional object ID, so renamed and duplicate-named objects rebind to the
same identity after reopening; older snapshots fall back to name matching.

## Seam Path

Click a vertex to anchor the path, then click another and the shortest route
between them along the mesh's own edges is marked as a seam. `Ctrl+LMB` clears
seams along the same route instead of setting them, `Backspace` undoes the last
segment, and `RMB`, `Enter`, or `Esc` finishes. The anchor is a green square and
the vertex the next click will take is a white one; between them the candidate
path is drawn live in blue. Committed seams, unselected UV edges and vertex
dots are black; selected elements are cyan. Finish marking with `E`, then press `U` or
`Shift+U` for automatic charting. **U** uses exactly the marked cuts;
if a patch is closed or has holes/handles, it asks for more seams and leaves
existing UVs intact. Marking alone does not create UVs.
Every mark is a camera-facing ribbon of constant pixel width rather than a `GL_LINES`
hairline, because a core profile is not required to honour `glLineWidth` and on
the common desktop drivers it does not.

Picking follows the rule the Blender add-on uses. A ray is cast into the
surface and the pick snaps to the hit triangle's corner nearest the cursor *in
screen space*; off the silhouette it falls back to the nearest vertex within a
radius stated in **pixels**, rejecting any candidate the surface stands in
front of. Ranking candidates by their distance to the view axis, as an earlier
version did, cannot tell the front of a mesh from the back, so the pick landed
on hidden vertices and the path shot across the model.

The path itself runs on a `dcc::UvPathGraph`: the welded triangle-edge graph in
CSR form, built once per mesh alongside the UV layout and rebuilt only when the
geometry changes. Welding is what lets a path cross a seam the importer already
split into duplicate UV corners. The graph is separate from the query on
purpose -- building it is linear in the whole mesh while a query is one
Dijkstra sweep, and an interactive tool asks for a path on every mouse motion.
The viewport additionally caches the vertex under the pointer, so the sweep
runs once per vertex crossed rather than once per motion event.

## Voxel sculpting

`Y` enters surface sculpt directly on the selected mesh. `D` converts to the
sparse voxel field when volumetric work is wanted and converts back without
dropping masks or Pose weights. Brushes are `1`-`8`, `B` opens the palette,
`A` loads a greyscale or color image as the brush alpha, and `Tab` or `Y`
commits the result back to the mesh.

The field stores a **signed distance band**: density is
`0.5 + d / (2 * kSculptBand)` clamped to 0..1, where `d` is the distance inside
the surface in voxels and `kSculptBand` is 3. Every brush is then a
displacement -- it moves the isosurface by a distance -- rather than a lerp of
an opaque scalar. That distinction is the whole design. `voxelize` seeds a
binary occupancy field, which carries no distance at all, and a brush written as
"lerp the scalar" can only move the surface when a cell happens to cross 0.5.
Measured on a solid ball, that left flatten at exactly zero effect over twenty
dabs and clay at about one voxel. Brushes reconstruct the distance locally
around each dab -- seeded from the stored band, from the interpolated isovalue
crossing where a cell is still saturated, then carried outward from the band's
edge as far as the dab can move the surface -- and write band values back.
`voxelize` writes the same band from the exact distance to the mesh, so a
freshly voxelized object is already a real band.

Two consequences worth knowing, because both were bugs first:

- **A held pointer converges.** The brush deposits on the surface, so half its
  ball lies outside it; raycasting the *current* surface for the next dab then
  finds it a step nearer the camera, centres the next ball there, and repeats.
  Held still, that grew the surface twenty voxels along the view ray.
  `SculptSession::stroke_point` answers "where does this dab belong", which is
  not the same question as `hit`'s "what does this ray meet now": it raycasts
  the surface as it stood when the stroke began, so new clay cannot pull the
  next dab toward the viewer.
- **The plane brushes fit their plane to the brush area**, not through the dab
  centre. On any convex surface the centre is the high point, so a plane through
  it lies above every other surface point under the brush: there is nothing
  above it to cut and nothing below it to fill. Fitting to the falloff-weighted
  mean of the surface under the brush is what lets flatten cut a peak and fill a
  dip, and it is shared by the clay brushes, whose plane is the same fit lifted
  outward so they build up instead of levelling off. Scrape and fill are that
  same fit with no lift and one direction each -- cut down to it, or fill up to
  it -- which is why each inverted is exactly the other.

Clay strips uses a max-norm footprint rather than a radial one, which is what
gives it flat-edged deposits; with a round falloff it is indistinguishable from
inflate, which is literally what it used to be.

Pinch is the one brush that does not write a new distance where it is looking.
It reads the field a little further out and puts it here, which draws the
surface in toward the dab's axis -- and inverted, reads from inside and lets it
spread. Moving the surface across itself rather than along its normal is why its
reticle has no stem.

Surfaces are extracted with surface nets -- a vertex per boundary cell, clean
near-regular quads -- and drawn as one GPU buffer per 8³ brick, so a dab
re-extracts and uploads only what it touched. There is no workspace wall: the
voxel size defaults to the current mesh's longest bound divided by 96.
A different mesh starts at that density again. `-`/`=` adjust only the
prospective voxel size; **Apply Voxel Remesh** (`Ctrl+R`) changes the grid.
The Tool panel shows the working-cell estimate and paint-transfer limits;
large jobs require a second explicit confirmation and oversized jobs are refused.
The brush radius ranges from 0.75 to 48 active voxels; finer remeshes lower
its world-space minimum. Strength is displacement per stroke, the same at any spacing or
voxel size, and pen pressure scales it (`9` cycles the pressure curve, `0` lets
pressure size the brush). Any mesh voxelizes solid, holes and seams included.

In voxel Sculpt, **Show Voxel Size** in the Tool panel or **View → Show voxel size**
(`Ctrl+Shift+R`) overlays sample cells and three bounded grid planes at the
active volume's actual spacing. It updates after an applied remesh and hides
outside voxel mode. **Show Remesh Preview** shows the prospective spacing
while adjusting the size, without resampling anything. Grid directions above 129 lines are omitted to keep the
view responsive; the corner cells still show the true cell size. This is a
view toggle and does not resample the volume.

`M` cycles the stroke: freehand, a line pressed and dragged, or a spline taking
a click per control (Enter lays it, Backspace takes one back, Escape drops it).
Both placed modes show the path before any of it is written. `x` toggles X
symmetry and `Shift+X`/`Shift+Y`/`Shift+Z` name the three axes. Surface
sculpting also supports X/Y/Z mirrors and radial symmetry; see the
[surface guide](SURFACE_SCULPTING.md).

`T` cycles Brush, Stamp, Tube, Paint and Grab; Grab pulls the clay under the brush along the pointer, and Ctrl at the press pushes it away from the camera.
Voxel Paint defaults to **Surface only**, painting a thin band with work
proportional to surface area. Turn it off for **Depth (brush radii)** and
paint that survives deeper carving. Material carried by sculpt brushes is
unchanged.
Stamp places a sphere, box, cylinder, cone or torus (`1`–`5`); a cone stands
on the surface. Drag to size and turn it, seeing it in the clay as you go;
Ctrl subtracts. **Blend** rounds the join into the clay, so parts grow out
of the form (0 keeps a hard crease). **Import part as stamp...**, or dropping
a glTF, OBJ or `.blend` file on the view with the Stamp tool, adds a kitbash
part to the stamp library; saved parts stand on the surface, +Y outward.
**Stamp library** opens a panel of thumbnails with folder chips and search;
each part carries its licence, detected from the kit it came from, and glTF
exports write the credits they owe beside the file. With **Adjust, then Enter** enabled, release leaves the stamp
live: its handles move, rotate and resize each axis, with Shift scaling
uniformly, and a right-drag resizes the whole stamp. Enter applies one
undoable edit; Escape or a right click cancels. Clicking elsewhere applies it and begins the next stamp.
Turn off **Adjust, then Enter** to apply on release. **Scale** and **Rotation**
also accept typed values. **Align: world grid** retains world axes and snaps
position/size to the grid, with turns in 15° steps. Its grid step follows zoom
unless a step is typed. See the [sculpt workflow](painting-sculpting.md).
The tube draws along the stroke, its thickness following pressure; the clay trails the pointer and a
translucent ghost shows the span it is converging on, so a stroke comes out
smoother than the hand that drew it and you can see where it is going. When
the pen lifts, the span the clay still owes keeps the pressure from before
the lift and tapers only over its last radius, so a stroke ends in a short
point rather than a long wire. It
joins the clay beneath with a small rounded fillet, not a hard crease. Over
the surface the reticle lies flat on it: outer ring the radius, inner ring
where the falloff halves, a stem along the normal as long as one stroke's
push, and a readout of what the last dab did. The numbers are in [`docs/VOXEL_SCULPTING.md`](VOXEL_SCULPTING.md).

## Surface sculpting

In sculpt mode `D` turns the displayed mesh into a sculptable triangle surface
and back to voxels. Dynamic topology adds and removes triangles under the
brush. `Q` cycles relative, constant, screen-pixel, and off detail;
`Shift+,`/`Shift+.` adjust it. Relative detail defaults to 0.5 times the brush
radius and accepts 0.01–1.0. Click **x Radius**, **Edge length**, or **Pixels**
to type a value; Enter applies it and Escape cancels. The stress tests found
no folded or sliver triangles. The palette (`B`) holds draw, clay, clay strips, smooth, flatten,
inflate, crease, grab, snake hook, mask, pose, draw sharp, pinch, scrape,
fill, plateau, subdivide, collapse, face sets, nudge, thumb, rotate, elastic
deform, relax, multiplane scrape, clay thumb, and layer; `1`-`8` pick the
first eight. `Alt+J` adds mud: noise fixed in space that breaks any brush's
build into lumps (off, 25, 50, 75, 100%); `Alt+Shift+J` sets the lump size.
A Ctrl tap or `V` switches a brush between add and subtract. Grab and snake hook follow the
pointer; the mask protects and darkens its region (`W` inverts it, `Shift+W`
clears it). Strength, spacing, falloff, and pressure use the voxel brush model.
The Pose brush (the `B` palette): dragging paints an intensity-weighted orange region and Ctrl
erases it; `W` inverts, `Shift+W` clears, and `Shift+S` smooths its boundary.
`G`, `R`, and `S` then move, rotate, and uniformly scale the region about its
weighted centroid; `Shift+R` bends it, `T` twists it and `Shift+T` warps it. `X`/`Y`/`Z` constrain a live transform, click or Enter keeps
it as one undo step, and right-click or Escape restores the exact starting
positions. The screen-sized gizmo exposes the same move, rotation, and scale
operations. Pose marking is transient and clears when dynamic topology or a
topology-changing undo makes its vertex IDs invalid. Pose needs surface
sculpt; in voxels `D` converts.

`Shift+M` arms a gesture that acts through the mesh; pressing it again steps
through box, lasso, line (takes the side left of the direction drawn) and
polyline (click corners; click the first or press Enter to close, Backspace
removes one). While it is armed, `M` steps what it does: mask (Ctrl erases),
hide (Ctrl reveals), a new face set, or project -- with the line, everything
past it goes flat against the plane it sweeps. Esc or right-click cancels.
`H` hides the face set under the pointer, `Shift+H` shows only it, `Ctrl+H`
inverts what is shown and `Alt+H` shows everything; hidden parts leave
drawing, picking and every brush, and dynamic topology pauses beside them.
Face sets are regions painted on the surface -- by gesture, or by the Face
Sets brush in the palette, which starts a new set each stroke (Ctrl grows the
one under it) -- and are tinted in their own colours (`Alt+K` toggles). `K`
masks the face set under the pointer and `Ctrl+K` unmasks it; `Shift+K` grows
it by a ring of triangles and `Ctrl+Shift+K` shrinks it; `Ctrl+Alt+K` makes a
face set of the mask and `Alt+Shift+K` one per loose part. Face sets and
hidden parts survive dynamic topology, leaving sculpt mode, and saving.
What you sculpt by hand is marked as yours, and strokes made by an agent
driving Formwright leave it exactly as it is (docs/AGENT_DRIVEN_WORKFLOW.md):
`Alt+M` tints the marked area, `Ctrl+Alt+M` clears the marks. They survive
dynamic topology, remeshing and saving.
`Shift+F` arms a mesh filter over the whole unmasked surface and, pressed
again, steps through Smooth, Inflate, Scale, Sphere, Random, Relax and
Sharpen: drag sideways over the view to set the amount live (left is
negative), release to keep it, right-click to undo the drag, Esc when done.
`O` steps surface radial symmetry through 2 to 16 copies around an axis
(`Shift+O` picks X, Y or Z), on top of the mirror axes. `Alt+X`, `Alt+Y` and
`Alt+Z` symmetrize: the positive half is mirrored over the negative one, cut
where the surface crosses the plane (with `Shift`, the other way round).
`Alt+Q` flood-fills detail: the whole surface is retessellated to the edge
length the current detail setting and brush would leave.
`J` scatters surface dabs off the stroke by up to a radius and `Shift+J`
turns each dab's alpha by a random angle; each steps 0, 25, 50 and 100%.
`Shift+C` cycles auto-masking: the connected part under the first dab
(dynamic topology pauses while it is on), cavities (strokes act in hollows and
spare peaks), peaks (the reverse), open edges held still, front faces only,
visible faces only, and the face set a stroke starts on.
On 1.3 million triangles, median dab time including CPU chunk rebuild fits a
60 Hz frame in the measured release build; occasional dabs take longer. See
[`docs/SURFACE_SCULPTING.md`](SURFACE_SCULPTING.md).

## Shading mode

The mode dropdown's **Shading** is Blender's Shading workspace: Material Preview
above a Shader Editor showing the selected object's material, with the Material
tab open. Nodes, links, Shift+A search, mute, reroutes and frames work as in the
World editor. See [`docs/SHADING_WORKSPACE.md`](SHADING_WORKSPACE.md),
including what baking cannot do.

## Real-time PBR shading

`z` opens the shading menu; `1`-`4` pick Wireframe, Solid, Material Preview, or
Rendered. Wireframe and Solid are unchanged — a flat pass and the
camera-relative three-point clay rig, both of which deliberately ignore
material maps so geometry stays readable. Material and Rendered are now
genuinely different rather than two names for one code path:

- **Material Preview** is lit by the environment only, the way Blender's is.
  Scene lights are ignored, so a material reads the same regardless of how the
  shot happens to be lit.
- **Rendered** adds the scene's punctual lights on top of the same environment,
  plus shadows.

Both evaluate a Cook-Torrance BRDF: GGX distribution with `alpha = roughness²`,
height-correlated Smith visibility, and Schlick Fresnel. Image-based lighting
uses the split-sum approximation — a nine-coefficient spherical-harmonic probe
for the diffuse term and a GGX-prefiltered equirectangular mip chain plus a
baked BRDF lookup table for the specular term.

The environment is generated, never loaded: an analytic studio sky (horizon
gradient, ground bounce, one soft sun disc) is rasterised into a 256x128 float
equirect at startup, projected to SH with `dcc::sh9_project_equirect`, and
prefiltered into six mips where roughness is `mip / (mips - 1)`. Nothing large
or binary enters the repository. The BRDF table is baked once with
`dcc::build_brdf_lut`.

`-` and `=` move exposure. Blender exports light intensity in watts, so the
scene-light term starts at a small exposure while the environment — authored
display-referred — starts at one; the two keys scale both together.

## Material channels

Every draw carries a full set of channel textures rather than a base-colour map
and a few scalar uniforms: **base colour, roughness, metallic, normal, height,
emissive**. A channel with no authored or painted texture is backed by a 1x1
texture holding that draw's constant. Those constants are deduplicated by
value, so a scene with thousands of untextured draws costs a handful of
textures, not thousands. The viewport prints the count at startup.

The normal channel is sampled as a tangent-space normal map. There is no
tangent attribute in the preview format, so the frame is derived per fragment
from screen-space derivatives of position and UV (the standard cotangent
frame). The perturbation is skipped entirely for draws whose normal channel is
still the flat 1x1 default. The height channel adds relief from its own
screen-space gradient.

## Shadows

`Alt+D` toggles shadows. They apply in Rendered mode only. A depth-only pass
from the strongest directional light renders into a 2048² depth map fitted to
the scene bounds, sampled with a 3x3 PCF kernel and a slope-scaled bias.

The map is **cached**: it is only re-rendered when the light direction, the
scene bounds, an object transform, or the map resolution actually changes. A
4.46M triangle scene cannot afford a shadow pass every frame, and does not pay
for one.

## Path traced render

**Path Traced shading** (`Z`, then `5`) path traces the live viewport the way
Cycles' viewport does: a worker thread accumulates samples at half the window
resolution, any orbit, pan, zoom or resize restarts the image, and scene edits
are picked up once they settle (at most every 250 ms, never mid-stroke or
mid-transform). The grid is hidden as in Rendered mode; selection outlines,
gizmos and overlays still draw over the traced image. The status bar shows the
sample count.

`F12` (or `Render Image` in the command palette) path traces the current view
on the selected CPU/GPU backend and shows it filling the window, refining as samples accumulate.
The compositor editor opens under the image (`F4` hides it, and it stays
hidden for later renders until `F4` shows it again): every node shows a small
live preview of its output above it, clicking a node shows that node's output
in the render (chips in the header pick between its outputs, or Show Result),
and clicking empty space goes back to the result. Edits recomposite the render
as you make them. `Esc` closes it and stops its sampling but keeps it; opening
the Compositor tab, or `Ctrl+F12` (Render > View Last Render), shows it again
without rendering, as Blender's F11 does.
`F12` restarts it, and `Ctrl+S` saves
`<project>_render.png` or `.exr` beside the project, according to File format. A persistent confirmation in the
render view shows the full destination, dimensions and saved sample count;
save errors appear there too. The **Output** dropdown at the top left selects
Combined (colour before compositing), Composite (the project's effects),
Albedo, Normal, Depth, named Viewers and captured render passes. Composite
is disabled when no compositor is loaded.
Enter opens the selector, Up/Down choose and Enter confirms; Tab still cycles
outputs. Ctrl+S saves the displayed output after it has finished updating.
The render sees what Rendered shading sees -- the same geometry, object
matrices, `Shift+V` render
visibility, painted maps, lights, procedural sky and environment exposure --
plus global illumination, soft sky shadows, emissive surfaces, and random-walk
subsurface scattering driven by the painted Subsurface channel. A live sculpt
and a live paint session are included as they stand when `F12` is pressed.

[Ray-tracing parity with Cycles](RAY_TRACING_PARITY.md) records the
remaining material, volume, sampling, geometry and camera gaps.

HDR/PNG16 export, OpenColorIO, pass capture and Cryptomatte are described in
[Render output](RENDER_OUTPUT.md); image inputs, outputs, groups and
utility nodes in [Compositor](COMPOSITOR.md).

**Tone mapping and denoising** are display settings, applied when the image is
resolved, so changing them never restarts a trace. `Shift+F12` (or `Render
Settings` in the palette) opens a compact panel with collapsible Render,
Output, Viewport Preview, Color Management, World and Materials sections.
Click a section title or press Enter/Space on it to fold it. `j`/`k` or
Up/Down pick a row; `h`/`l` or Left/Right change its value. Mouse arrows also
change values, and the wheel navigates when the panel needs to scroll.
The panel includes an F12 Render button.

| Setting | Values | Default |
| --- | --- | --- |
| Tone map | Standard (the viewport's gamma 2.2 and clip), Filmic (ACES fit), AgX | AgX |
| Exposure | -6 to +6 EV in half stops, before the tone map | 0 |
| Viewport denoise | Off / Edge-aware / OpenImageDenoise, for Path Traced shading | Off |
| Viewport resolution | Auto, 1/1 through 1/4, or 1080p | 1080p |
| Render denoise | Off / Edge-aware / OpenImageDenoise, for the F12 render | OpenImageDenoise |
| Denoise strength | 0.25 to 4 (edge-aware only) | 1 |
| Viewport samples | 1 to 1024; Path Traced shading stops refining there | 10 |
| Render samples | 1 to 65536; the separate F12 limit, for CPU and GPU | 16 |
| Device | GPU / CPU, for Path Traced shading and F12 | GPU |

Viewport preview settings are saved per project in `<project>.render.json`.
The 1080p mode preserves aspect ratio, fits within 1920×1080, and does not
upscale smaller windows. See [render preferences](RENDER_OUTPUT.md#viewport-path-render-preferences).

Inside the F12 view, `T` cycles the tone map, `[` and `]` step exposure and
`D` toggles its denoiser. The denoiser is an edge-aware a-trous wavelet
filter guided by first-hit albedo, normal and depth, with the tolerance set by
each pixel's measured variance (and by neighbouring pixels while there are
fewer than 16 samples), so it smooths hard early and backs off as the image
converges.

OpenImageDenoise (Intel's ML denoiser, the one Cycles uses) is sharper at low
sample counts and slower. It is opened at run time rather than linked: from
`FORMWRIGHT_OIDN_LIBRARY` in the environment, then the path the build was
configured with (by default a sibling Blender checkout's prebuilt
`blender/lib/linux_x64` copy), then `OpenImageDenoise.dll` beside the
executable on Windows, which `scripts/build_windows_native.ps1` downloads
(the pinned, hash-checked official 2.5.1 release) and copies there. Where it
cannot be opened the setting says so and the edge-aware filter is used.

**GPU tracing** runs the same integrator as a single OpenGL 3.3 fragment
shader that reads the scene from buffer textures and adds one sample per pass
into float targets; the film is read back so tone mapping and both denoisers
apply unchanged. It needs nothing beyond the viewport's own GL context, so it
also works under WSLg (whose driver stops at GL 4.2, below compute shaders).
If the shader cannot compile or the scene exceeds the GPU's buffer limits, the
viewport says why and uses the CPU tracer; choosing GPU again retries. Under
WSLg the first GPU pass of a session stalls for about 12 s while the D3D12
layer compiles the shader; afterwards the 322k-triangle sculpt traces at about
13 ms per half-resolution pass.

The same renderer runs without a window:

```sh
./build/dev/formwright_render scene.glb out.png --width 1280 --height 720 \
  --samples 256 --tone-map agx --stops 0 --denoise oidn
```

Limits today: CPU only. Scene lights are
points, spots and suns with hard shadows, as in the viewport; emissive surfaces
light the scene but are found only by bounced rays, so small bright emitters
are noisy. See [Evaluation and rendering](EVALUATION_RENDERING.md).

## Retopology

Select the high-poly (a sculpt) and choose **Retopo** from the mode menu or
the command search. The shelf walks through it in four steps, and a hint
above the status bar always says what the next click does.

1. **Start** -- **Auto Retopo** lays a closed, all-quad mesh over the
   high-poly at the **Faces** target. With **Follow forms** on (the
   default) its loops follow the sculpt's forms: a smooth cross field is
   pulled toward the surface's principal curvature directions, a lattice is
   locked to it and extracted as quads (after Jakob et al., *Instant
   Field-Aligned Meshes*), and only the knots around poles are relaxed.
   Off, the mesh is even but its loops go anywhere. With **Mirror X** on,
   either way only the +X half is built and mirrored, so the result is
   exactly symmetric with a centre loop. It is a start to refine; Ctrl+Z
   takes it back.
2. **Build** -- **Draw** (1): click four points on the surface for a quad,
   clicking existing vertices to share them (the first point again closes a
   triangle; Backspace takes a point back, Esc clears them). Hold Shift over
   an open edge and drag to grow a strip of quads; drag a vertex to move it.
   **Tweak** (2) drags vertices along the surface, **Relax** (3) evens the
   spacing under a brush, **Erase** (4) deletes a vertex or face. **Mirror X**
   (M) mirrors every edit across the high-poly's own X axis, sharing the
   vertices on the centre line. Every vertex stays on the high-poly.
3. **Check** -- live counts of quads, triangles, vertices, poles, open edges
   and any edge with three or more faces.
4. **Finish** -- **Done** (Enter) writes `<name>_retopo` beside the
   high-poly, in its space and with its transform, and selects it; **Tab**
   does the same and opens UV Edit on it. Next: mark seams and unwrap, then
   `Ctrl+Alt+B` to bake the high-poly onto it. Selecting `<name>_retopo` and
   choosing Retopo again continues it, quads and all.

While retopo is on, other objects are ghosted so an older low-poly inside
the sculpt cannot poke through, and only the faces turned toward the camera
are drawn over the surface.

## Baking maps

Select the low-poly and press `Ctrl+Alt+B` (or **Render > Bake Maps**):
Properties opens on the **Bake** tab, which walks through a bake in five
numbered steps and always names what is missing.

1. **Low-poly** -- the selected mesh. Without UVs the tab says so and offers
   UV Edit; a bake lands on the UVs.
2. **High-poly** -- *Auto* picks the densest mesh overlapping the low-poly;
   click to choose another, or *none* to bake from the low-poly itself.
3. **Maps** -- **Normal** is on by default. Height, Ambient Occlusion and
   Curvature are the other geometric maps; **Base Color, Roughness,
   Metallic and Emission** carry the high-poly's material (constants or
   textures, read through its own UVs) across. *More maps* adds thickness,
   world normal, position, material ID and face-set ID.
4. **Settings** -- size (512 to 4K, 2K by default), **Cage %** (how far
   rays look for the high-poly, as a share of the low-poly's size) and the
   normal convention: OpenGL (Blender, glTF, Unity) or DirectX (Unreal).
5. **Output** -- *Use on the low-poly* plugs normal, height and the PBR maps
   into its material at once (Material shading shows them; *Put the
   material back as it was* undoes it), and *Save PNG files* writes
   `<object>_<map>.png` to a `<project>_bake` folder beside the project
   (16-bit for normal and height).

The bake runs on a worker with a progress bar and **Cancel**; only the maps
chosen are computed, so a normal-only bake casts no AO rays. Afterwards the
tab reports what was baked, from what, and how many texels missed the
high-poly; when some did, one button raises the cage and bakes again.

## GPU texture painting

`p` enters and leaves paint mode on the object the outliner cursor selects.
The session owns one 2048² render target per channel (1K/2K/4K with `Ctrl+R`),
and those targets bind into the same channel slots the mesh shader already
samples — so a stroke appears in the lit preview immediately, with correct PBR
response, no CPU round-trip and no flush step. Entering paint mode seeds the
base layer from the object's authored material, so nothing is wiped.

Left-drag paints, so the camera keeps its other buttons: **middle-drag orbits**
and Shift+middle-drag pans, without leaving the session; right-drag sizes the
brush (across) and sets its opacity (up and down). Strokes are resampled to an even
dab spacing, so a slow drag and a fast one deposit the same paint. Each dab is
a single draw that rasterises the object **in UV space** — the UV coordinate is
the clip position, so every covered fragment is exactly one texel of the paint
target. Each fragment then projects its own world position through the view to
test a screen-space brush disc, and rejects itself against a depth prepass
using `dcc::visible_surface`'s shader twin, so a texel hidden behind another
surface is never painted. There is no ray casting, no BVH and no picking
buffer. The prepass is cached across a stroke and invalidated the moment the
camera or an object pose changes — an orbit, a pan, the wheel, a numpad view,
the ortho toggle, framing, a transform — because it stores view-space depth,
and a stale one would either paint through geometry or refuse to paint at all.

### Channels: one stroke, as many as you arm

All six channels are written by one multiple-render-target draw, and each has
its own **armed** flag and its own stored value, so a single stroke can lay
down base colour *and* roughness *and* metallic together. A disarmed channel
writes alpha zero, which the premultiplied blend leaves untouched, so arming
more channels costs nothing extra per dab — the pass is the same pass. Base
colour alone is armed when a session opens.

`1`-`6` choose which channel the picker edits; `Shift+1`-`Shift+6` arm or
disarm one. The paint HUD lists all six with their armed box and current value,
and a stroke with nothing armed says so rather than silently doing nothing.
Those rows are laid out as fixed columns -- box, name, value -- rather than one
packed string, because the HUD font is proportional and channel names differ in
width, so a packed string put the six values on six different left edges.
Undo captures exactly the channels the pass wrote, so a three-channel stroke is
one record holding three channels' tiles and one `Ctrl+Z` takes all three back.

### Choosing a colour

`k` opens the picker on whichever channel `1`-`6` selected. For base colour and
emissive it is a saturation/value square with a hue strip: click and drag
either, and the readout under them gives the hex. Under the square, **H**,
**S** and **V** rows each pair a slider (its track shows what moving it does
to this colour) with its number: hue in degrees, saturation and value in
percent. Drag or click a slider to set one component alone; click a number to
type it (`120`, `45%`), `Enter` commits and `Escape` abandons. The same picker
serves voxel Paint, where the panel's colour swatch opens it. For roughness, metallic and
height a colour wheel would be meaningless, so those get a single 0-1 track and
a numeric readout instead; the normal channel keeps its tilt ramp rather than
pretending to be a colour. `Enter` types a value into the field — a hex colour
(`#C4443E`, `c4443e` or `#F0C`) for the colour channels, a decimal or a
percentage (`0.45`, `45%`) for the rest — `Enter` again commits it and `Escape`
abandons it. The eight presets sit under both widgets as quick picks, and `c` /
`Shift+C` still cycle them into the selected channel.

The conversions behind all of that (`dcc::hsv_to_rgb`, hex parse and format,
the 0-1 track mapping) live in `include/dcc/color_picker.hpp` with headless
tests in `tests/test_color_picker.cpp`.

### Layers

A session is a stack of layers, not one flat set of channels. The bottom layer
(`Base`) holds the seeded material; `Ctrl+N` adds a transparent layer above it.
Painting always lands in the **active** layer, and the channel textures the
mesh shader samples are the GPU composite of the visible stack — the
premultiplied twin of `dcc::PbrMaterialDocument::composite` for normal,
multiply, add and screen. The composite is rebuilt only when a layer texture,
its visibility, or the stack itself changes. Layers also take masks, folders,
fill and filter layers and smart materials; the
[PBR painting guide](PBR_PAINTING.md) covers each, with its keys.

### Undo

Texel edits are megabytes, so they never enter the transactional journal: paint
undo is a separate tile-snapshot history (`dcc::TileHistory`, headlessly tested
in `tests/test_paint_undo.cpp`), the same split Blender draws between image
undo and global undo. Mouse-down to mouse-up is one record. Before the GPU
touches a 128-pixel tile, its previous contents are snapshotted once; capture
is **sparse**, so a stroke crossing scattered UV islands snapshots only the
tiles those islands cover and nothing of the empty atlas between them, and only
the channels the brush actually writes. The history has a 256 MB budget: a
stroke that would exceed it stops recording before any GPU copy, says so, and
still paints — it is simply not undoable. Oldest strokes are evicted first.
`Ctrl+Z` / `Ctrl+Shift+Z` undo and redo, and the HUD shows the depth and the
bytes held.

### Saving painted work

`Ctrl+S` writes the whole layer stack — seven RGBA channels per layer plus each
layer's name, visibility, opacity and blend — into a versioned, checksummed
`.andcc` package next to the loaded scene (or `formwright_project.andcc` in the
working directory when no scene was supplied). `Ctrl+Shift+S` opens Save As and
sets the chosen path as the current project. Saving replaces this object's stack while retaining other
objects' saved paint and the package's other content. `Ctrl+L` loads the current
object's stack by name at its stored resolution. Both report success or failure
in the paint HUD. Normal and height keep 16-bit texels alongside an 8-bit
compatibility copy; the other five channels use 8-bit texels. This keeps
painted height ramps smooth without the memory cost of seven float channels.

Material and Rendered shading sample those saved channels directly, so the
paint stays on the mesh after the brush is off and after the project is
opened again. Entering Paint is only required to keep editing it.

An unsaved indicator stays visible even with the brush switched off. Closing
the window, leaving via Escape, starting a session on another object, or loading
over edited paint offers **Save / Discard / Cancel**. Enter saves; Escape cancels.
A failed save keeps the session open. Pending dabs finish before the action, so
saving during a drag includes its latest edits. This protection performs no
per-stroke autosave or disk writes. Undo marks the session dirty conservatively,
even if it happens to return to the saved image. `p` on the same object only
toggles the brush and retains layers and history.

Tablet pressure comes from the native Windows pointer API on Windows: SDL2
forwards `WM_POINTER` messages, and the viewport reads the pen's pressure from
them (Windows Ink and XP-Pen drivers). Elsewhere it comes from SDL3's pen
events, when the viewport is built against SDL3 -- SDL2 exposes stylus pressure
only through touch-device events, never for a tablet pen. CMake prefers SDL3
wherever it finds it (except on Windows) and falls back to SDL2. Ubuntu 22.04
packages no SDL3; build it once into your home directory:

```sh
git clone --depth 1 --branch release-3.2.x https://github.com/libsdl-org/SDL.git
cmake -S SDL -B SDL/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX=$HOME/.local/sdl3 -DSDL_TESTS=OFF
cmake --build SDL/build --target install
cmake -S . -B build/release -DCMAKE_PREFIX_PATH=$HOME/.local/sdl3   # "Viewport windowing: SDL3::SDL3"
```

| key | action |
| --- | --- |
| `p` | enter / leave paint mode on the outliner's selected object |
| `Shift+P` | paint channel picker console (`j`/`k`, `1`-`6`, Enter) |
| `1`-`6` | channel the picker edits: base colour, roughness, metallic, normal, height, emissive |
| `Shift+1`-`Shift+6` | arm / disarm that channel — every armed channel is written by the one stroke |
| `k` | open / close the colour picker for the selected channel |
| `Enter` (picker open) | type a hex colour or a 0-1 value; `Enter` commits, `Escape` abandons |
| `c` / `Shift+C` | next / previous preset — an RGB colour for the colour channels, a value on the 0-1 ramp for the scalar ones, a slope for normal |
| `,` / `.` | brush radius down / up |
| `Shift+,` / `Shift+.` | dab spacing down / up |
| `;` / `'` | hardness down / up |
| `9` / `0` | opacity down / up |
| `Ctrl+Z` / `Ctrl+Shift+Z` | undo / redo one stroke |
| `Ctrl+N` | add a transparent layer above the stack and make it active |
| `Ctrl+J` / `Ctrl+K` | active layer down / up the stack |
| `Ctrl+H` | show / hide the active layer |
| `Ctrl+B` / `Ctrl+Shift+B` | next / previous blend mode (normal, multiply, add, screen, overlay, soft light, darken, lighten, difference, subtract) |
| `Ctrl+9` / `Ctrl+0` | active layer opacity down / up |
| `Ctrl+F` | add a fill layer from the material library (`resources/materials`) |
| `Ctrl+Shift+F` | next material on the active fill layer |
| `Ctrl+U` / `Ctrl+Shift+U` | fill repeats across the UVs up / down |
| `Ctrl+M` | add a layer mask, then cycle: paint mask black → white → the layer |
| `Ctrl+Shift+M` | bypass / restore the active layer's mask |
| `Ctrl+G` / `Ctrl+Shift+G` | give the active layer's mask stack a generator (edge wear, cavity dirt, top-down dust, thin areas, grunge), or step it to the next / previous one; baked curvature, AO and thickness are made first. Painted mask strokes stay on top as touch-ups |
| `Ctrl+Alt+G` | how that generator combines (normal, multiply, add, subtract, min, max) |
| `Ctrl+Alt+N` | put the active layer in a new folder; `Ctrl+Alt+K` moves a layer into the folder just above, `Ctrl+Alt+J` out. Folders pass their visibility and opacity to what they hold; `Ctrl+Shift+J/K` moves a folder with its contents. The J chords need the brush on: with it down they are Join's |
| `Ctrl+Shift+I` | ID mask: the next click on the object masks the active layer to the region under it, by material slot (or by face set on a one-material sculpt); Shift+click adds regions and stays armed, right click ends. The parameter panel switches materials / face sets and sets the colour tolerance |
| `B` / `Shift+B` | paint tool: paint, blur, sharpen, smudge, clone, fill bucket. Clone takes its source from Alt+click (or `Ctrl+Alt+C` at the pointer); the bucket fills the UV island under a click, the whole object with Ctrl+click |
| `A` / `Alt+A` | load / clear the brush alpha (shared with sculpting); it shapes every dab, turned per dab by `Shift+J` or along the stroke when the alpha follows it |
| `J` / `Shift+J` | dab scatter and size jitter: off, light, strong / random alpha turn |
| `N` / `Shift+N`, `Alt+G/R/S` | load / show-hide the screen stencil (shared with sculpting); move, turn or scale it with the mouse, click to place |
| `Ctrl+Alt+E` | export preset for `Ctrl+Shift+S`: separate maps, glTF (occlusion-roughness-metallic, OpenGL normals), Unreal (ORM, DirectX normals), Unity (mask map: metallic, occlusion, detail, smoothness); occlusion comes from the bake |
| `Ctrl+Alt+B` | open the **Bake** tab on the selected low-poly (also Render > Bake Maps and the command search) |
| `Ctrl+E` | material library (its x or Esc closes it): click a material for a new fill layer, a smart material to apply it; its button saves the current stack as a smart material |
| `Ctrl+Alt+F` | apply the next smart material from `resources/smart_materials` and the user's own |
| `Ctrl+S` / `Ctrl+L` | save the current project / load the painted layer stack |
| `Ctrl+Shift+Z` / `Ctrl+Y` | redo a stroke (with the brush down too, when the scene has no edit to redo) |
| `Alt+D` | toggle shadows (Rendered mode) |
| `Shift+D` | duplicate the selection and what it holds |
| `Ctrl+C`, `Ctrl+V` | copy the selection; paste into the active collection |

Live paint and sculpt strokes take the pen's pressure per dab, interpolated
between pointer events, on Windows and in SDL3 builds; SDL2 builds elsewhere
use full pressure. Tilt is read but not yet used. Whether a pen under WSLg
reaches SDL3 depends on WSLg forwarding it, which has not been checked with real
hardware.

Paint shortcuts and brush adjustments work with the outliner open. An open
console consumes its navigation and choice keys, while other paint bindings
still work, including Ctrl+S and Ctrl+Z. Search and typed colour fields retain
text input, so typing digits or punctuation does not also change the brush.
With the brush off, `k` returns to outliner navigation. A heads-up panel above the
status bar reports all six channels with their armed state and value, then
radius, hardness, opacity, spacing, preset, undo depth and the layer stack, and
the brush draws a two-ring cursor whose inner ring is where the falloff
begins. Radius, hardness, opacity and spacing each get a slider: a track of
fixed width, and the figure right-justified against the panel's right edge to
its right. Both columns are measured from that edge rather than laid out left
to right, so a figure that grows -- 8 px to 512 px -- cannot push its own
slider off the panel, and the four sliders line up with each other whatever
they read. Sculpt's radius, strength and spacing use the same treatment. Painting is a display-side session: it is saved to
its own `.andcc` package, not written back into the `.andmesh` snapshot.

## Transforms

With the outliner closed, `g`, `r`, and `s` start a Blender-style modal move,
rotate, or scale on the object the outliner cursor selects. While the gesture
runs, `x`/`y`/`z` constrain to an axis (pressing the same key again releases
it), digits type an exact value, left-click or Enter confirms, and right-click
or Escape cancels and restores the starting transform. `Alt+G`, `Alt+R`, and
`Alt+S` clear translation, rotation, or scale.

Only the *confirmed* result of a gesture is committed as a
`SetObjectTransform` transaction; the intermediate mouse-move states are never
journalled. `Ctrl+Z` undoes and `Ctrl+Shift+Z` redoes through the core's
inverse-command history, and the viewport re-derives its display transforms
and outliner labels from the transactional scene afterwards. Cancelling a
gesture commits nothing.

Transforms pivot on the object's own bounding-box centre and compose down the
parent chain, so moving a collection moves everything beneath it. Imported
geometry is baked in world space; the edit is a display transform on top of it.

## Inspecting objects

`b` toggles a bounding box for the selected object, drawn with its local axes
and a panel reporting size, centre, position, rotation, and scale. During a
transform the resting cage stays visible as a faint reference, a constrained
axis extends into a full guide line, and a rotation draws its swept arc.

The same panel quotes a voxel-remesh cost for the object's baked local bounds —
cells along the longest axis, total bounding cells, and an OK/HEAVY/EXTREME
band — using the risk model from the Calipers add-on. It also reports the
effective world-space cell size along each transformed object axis. `[` and
`]` halve and double the baked local voxel size used by the Object guide;
Ctrl+Shift+R shows a bounded box, eight sample cells, and capped mid-plane
grid slices. The score indicates a risk band, not memory use or a predicted
face count. Ctrl+Alt+R remeshes the selected mesh at that baked local size.
A HEAVY or EXTREME estimate requires a second press. Ctrl+Z restores the
previous draw and Ctrl+Shift+Z puts the remesh back; this shares its order
with scene undo, and a newer edit drops redo. The new mesh does not keep UVs.
In either sculpt representation Ctrl+R belongs to explicit remeshing. The
texture size a mesh with no paint yet starts at (1K, 2K, 4K) is **Texture
size > New paint** in the Paint tab; it never resizes a mesh's existing
layers.

The Properties panel shows all of this without the keys: the Object tab, and
the Tool tab in Surface Sculpt, have a voxel size to drag or type, the cells and
rough triangle count it would make, its cost, a Voxel Remesh button (a costly
one asks to be confirmed) and a switch for the guide. Voxel Sculpt has
**Preview voxel size**, **Apply Voxel Remesh**, active/prospective spacing and
paint-transfer estimates. Size controls change the preview; Apply changes
the grid, preserves spatial paint and creates one reversible history entry.
Formwright has no modifier stack.

In Surface Sculpt (`Y`), Ctrl+R voxel-remeshes the current surface
at the displayed sculpt/world-space size. Ctrl+[` and Ctrl+] adjust it;
Ctrl+Shift+R toggles the guide. A HEAVY or EXTREME estimate requires a second
Ctrl+R. Remesh is one entry on the surface undo stack, with strokes, so
Ctrl+Z restores the previous surface, including its mask, and a later stroke
drops redo. The new surface inherits mask values from nearby old vertices.
Remeshing creates new topology and does not retain UV coordinates.

The collection button at the head of the outliner adds an empty collection
inside the selected one, or at the scene root. Delete removes a collection and
moves what it held up a level; Delete Hierarchy, from the row's right-click
menu, removes its contents as well. One Ctrl+Z undoes either.

Everyday Outliner edits, each one Ctrl+Z (Blender's name in brackets where it
differs). The active collection is marked at its icon and takes whatever is
added; clicking a collection, or something in one, makes it active. Dragging a
row onto another parents it there, and the object stays where it is on screen.
Ctrl+click on an eye or camera isolates that row with what holds it and what it
holds, again shows everything; Shift+click includes what it holds. A hidden
collection hides its contents. `Ctrl+M`'s list ends with New Collection. Click
empty space to deselect, or drag from it (or from a row's blank part) for a box;
`A`, `Alt+A` and `Ctrl+I` select all, none and the inverse, and `Ctrl+Shift+A`
adds what the selection holds. `Ctrl+H` hides the selection, `Ctrl+Shift+H`
everything else, `Alt+H` shows everything. Blender's `H` stays the outliner's
vim-style key.

The funnel at the outliner's head chooses the toggle columns (Exclude from View
Layer, Selectable, Hide in Viewport, Render, Holdout, Indirect Only) and what
the list shows (by type, Object Children, Sort Alphabetically). Excluded
collections are out of the viewport and the render, shadows too. Bulk selection
passes over what is not selectable. Holdout cuts a black hole of no coverage in
the camera's view and Indirect Only hides the object from the camera alone; both
go on casting light and shadow, and both reach everything under the row. A
collection's right-click menu sets a colour tag. Deleting an object keeps its
children, moved up a level; Delete Hierarchy takes them too.

An object can be in several collections: `Ctrl+Shift+M` links the selection
into another, it then has a row in each, and it shows if any of them does.
Right-clicking a row unlinks it from that collection. Parenting an object keeps
its collection; dragging to a collection, or to the Scene Collection's row at
the top, moves it. Add > Collection Instance places an Empty showing a
collection, which can be excluded and still be instanced. A mesh row's chevron
opens rows for its mesh and materials; clicking one opens it in Properties. See
`docs/OUTLINER_MODEL.md`.

The menu at the outliner's head chooses what it lists, as Blender's Display Mode
does: View Layer, Scenes, Blender File, Data API (every property, editable from
its row) and Orphan Data, whose Purge removes what nothing uses and undoes with
one Ctrl+Z. The same menu opens a Second Outliner beside the first, with a mode
of its own, whose clicks select in both. The funnel's Pin These Filters keeps the
columns and filters for later sessions.

A left click in the view selects the mesh under it (Ctrl adds or removes, and a
click on nothing clears); a left drag still orbits.

`m` toggles per-object RAM and VRAM columns in the outliner. Collections report
their rolled-up subtree. Because a texture shared between objects is counted in
each object that samples it, the column deliberately sums to more than the
scene total; shared entries are tinted, and the footer reports the deduplicated
scene figure.

## Outliner folding and visibility

`c` collapses the selected collection and `Shift+C` collapses every one; `o`
and `Shift+O` expand. `v` toggles viewport visibility for the selected object,
`Shift+V` toggles render visibility, and `u` reveals everything again.
Material Preview uses the eye flags; Rendered and Path Traced use the camera
flags. Lights follow the same rule as meshes, including visibility inherited
from collections. Changes take effect immediately in cached previews.

`/` filters the tree to matching objects and the collections needed to reach
them, so a search shows every hit at once rather than moving the cursor to one
of them. `n`/`N` still step between matches, and Escape restores the full tree.
`Shift+A` opens the left command console — add and configure stay in that
same panel. Escape closes search, then the console, then the outliner, then
the window.
Preview `.andmesh` files carry collection hierarchy, cameras, and stable
transactional IDs in the current `ANDCCM09` format while retaining readers for
older versions.

## Journal-driven editing

`--journal PATH` binds the viewport to the transactional core. On startup every
preview object is mirrored into a `dcc::Scene` as identity only -- a name, a
transform, and the fact that the object exists. Geometry is deliberately *not*
copied: a production `.andmesh` is hundreds of megabytes that already live in
the display buffers, so objects are created with no mesh reference and the
preview draws stay their only owner.

If the journal already exists and is non-empty it is recovered first. Current
preview/project snapshots bind objects by persistent ID; legacy snapshots bind
unclaimed objects by name. Otherwise the ingest is committed, which makes the
same objects and IDs immediately visible to the CLI:

```sh
./build/dev/formwright_viewport --journal /tmp/session.andcc-journal &
./build/dev/formwright_cli --journal /tmp/session.andcc-journal \
  --request '{"version":1,"method":"scene.get"}'
```

The running viewport polls the journal about five times a second and applies
whatever another process appended, so an external agent drives the live window:

```sh
# rename object 1 to "Hero" -- the outliner label changes in place
./build/dev/formwright_cli --journal /tmp/session.andcc-journal \
  --request '{"version":1,"method":"apply","transaction":"RO,1,4865726f"}'
```

`RenameObject` relabels the outliner, `SetObjectTransform` moves the object,
and `DeleteObject` stops its draws. A brief "Journal" toast in the bottom-right
names each transaction as it arrives.

Journal-backed history operations are serialized across processes with a
persistent `.lock` sidecar. While holding that lock, a writer refreshes the
durable scene, validates its transaction against that exact revision, and then
appends and flushes one checksummed record. A stale conflicting viewport, CLI,
or Python writer is therefore rejected before it can put an invalid transaction
in the log. The low-level `Journal::append` also takes the lock for record
integrity, but callers that author scene edits should use `History`: a raw
append has no scene against which it could validate semantic conflicts.

The Outliner's visibility/render flags belong to the saved preview scene.
They are separate from the low-level transactional `dcc::Object` API, which
has no visibility field; journal-only consumers do not gain those flags.

```sh
cmake --preset dev
cmake --build --preset dev --target formwright_viewport
./build/dev/formwright_viewport [SCENE.andmesh] [--journal session.andcc-journal]
```

On Debian/Ubuntu install `libsdl2-dev libglew-dev libgl1-mesa-dev libfreetype-dev`.
Missing SDL, OpenGL, or GLEW disables the viewport at configuration time;
FreeType is required once those packages enable the viewport.
`-DFORMWRIGHT_BUILD_VIEWPORT=OFF` disables the probe explicitly. Launch requires
a graphical session and an OpenGL 3.3 driver.
