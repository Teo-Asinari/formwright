# Viewport UX: visible tools with keyboard accelerators

Formwright is keyboard-first without being keyboard-only. Object, UV Edit,
Sculpt, Paint, and Shading are visible top-level workspaces; their clickable dropdown,
shortcuts, and `Ctrl+P` commands all invoke the same handlers. Escape peels a
layer and never quits. The outliner retains its vim-shaped navigation
(`j`/`k`, Home/`G`, `/`, `h`/`l`); plain `g` is always Grab.

The user revised the direction on 2026-10-27: the interface should be
visually explicit, borrowing Blender's discoverability. Menus, the active
mode, tools, settings and properties must be reachable with a mouse. Keys
remain accelerators, and visible controls invoke the existing action paths.

## Current controls: November 2026 updates

The [generated keyboard reference](KEYBOARD_SHORTCUTS.md) is refreshed from
the registered keymap by the documentation commit hook. The current workflow
rules below supersede the older dated batches in this file.

- **Object transforms:** Ctrl during G/R/S snaps translation to the world
  grid, rotation to 15°, and scale to tenths. Tab toggles snapping within the
  active transform. During a move, F lands the object on the surface under
  the pointer; N toggles normal alignment. Away from a hit, movement remains
  free. The handles wear their axis colours, darkened, and lighten under the
  pointer: a cone
  moves along its axis, a quarter arc rotates about one, the cube past each
  arrow scales that axis, a square between two axes scales that plane, the
  centre cube scales uniformly and the ring round it moves freely. Voxel
  stamps take the same handles. Their colours are on the Lookdev page "Move,
  rotate and scale gizmos". Ctrl and F also work with the handles;
  Ctrl+Shift+G shows/hides them.
- **Join:** with several meshes selected, Ctrl+J merges into the active mesh;
  Ctrl+Shift+J joins as voxels and opens voxel Sculpt; Ctrl+Alt+J carves the
  others out of the active object. Object and right-click menus expose the
  same operations. Each is one undo step and takes the active material.
  The Outliner forwards Join instead of using Ctrl+J as row navigation.
  The voxel joins work at the finest detail any part asks for -- the cell
  it would be sculpted at alone, or its own triangles' size if finer --
  capped at 300³ cells over all the parts' bounds (the status line says
  so, and how many cells across it used). Sculpt opens on that volume
  rather than voxelizing the joined mesh again, and Ctrl+Z there, with no
  stroke left to undo, takes back the join. A voxel sculpt's grid lives in
  its object's rigid frame, so moving, turning or evenly scaling the object
  in Object mode and sculpting again reuses its voxels exactly ("as you left
  it"); only a squash, shear or mirror voxelizes afresh. A paint session kept after
  leaving Paint no longer takes the Ctrl+J chords: its layer keys on them
  need the brush.
- **Paint undo with the brush down:** Tab, Object mode and P keep the paint
  session and its history. With no scene edit to take back, Ctrl+Z steps the
  paint strokes instead of reporting nothing to undo. Ctrl+Y redoes, as
  Ctrl+Shift+Z does.
- **Paint texture size:** a setting, **Texture size > New paint** at the foot
  of the Paint tab, not a key: Ctrl+R used to step it app-wide from anywhere.
  It sizes only a mesh's first paint session; the open mesh's own size is
  shown beside it and never changes.
- **Stamp along stroke:** the Stamp tool's **Along stroke** lays a row of
  stamps down a drag or a line/spline path, each turned to follow it.
- **Live stamps:** dragging shows the stamp in the clay. With Adjust, then
  Enter enabled, release leaves handles for move, turn and independent-axis
  scale (Shift: uniform scale); right-drag scales the whole stamp. The outline
  fades while the clay shows the stamp. **Blend** in the Tool panel rounds
  the join into the clay and reshapes a live stamp at once. With the Stamp
  tool, a dropped glTF, OBJ or `.blend` file becomes a stamp (a kitbash
  part) instead of replacing the scene.
- **Alpha library panel:** **Alpha library...** in the Brush image section
  shows every brush image under the folders added to it, plus Formwright'
  own `alphas` folder (always
  looked in, never removable), as a thumbnail (PSD
  included, which the system dialog cannot preview), with folder chips,
  type-to-search and **Click loads as Alpha / Stencil**. It stays open while
  images are tried; Esc clears the search, then closes; a press outside
  closes. Hovering it no longer hovers the panels underneath.
- **Material library panel:** the **Material:** row in voxel Sculpt and
  Paint opens it beside the panels. Brush materials sit in a folding
  category tree (shipped, procedural and your own, Yours first), under
  Favourites and the last eight applied (Recent); both are kept in
  `material_marks.txt` beside the settings. Typing searches names,
  categories, uses, tags and traits (metal, glossy, matte, glows,
  translucent), every word having to match, and opens every folder; Enter
  applies the first match. Hovering a material shows a card: a large
  sphere, its category, what it is for, its tags, and every channel it sets
  (base colour hex, roughness, metallic, emission, subsurface) or, for a
  procedural one, its averages and what voxel Paint does with its pattern.
  A click applies a material and leaves the library open; right-click or
  the star marks a favourite. Esc clears the search, then closes; a press
  outside closes. **Import texture folder...** at its foot reads a folder of
  texture maps as material sites ship them (ambientCG, Poly Haven, Quixel:
  `_Color`/`_albedo`/`_diff`, `_Roughness` or `_Gloss`, `_Metalness`,
  `_Displacement`/`_height`, or a packed `_arm`/`_orm`) and adds it as a
  patterned material that voxel Paint lays triplanar with its height as
  relief. Its maps are shrunk to a 512 px tile and copied, with a
  `material.txt` manifest (name, category, tags, uses, source), into
  `texture_materials/<name>/` beside the settings; edit the manifest to
  refile it, delete the folder to remove it. The category is guessed from
  the name (bricks: Stone & Earth/Built; rusty metal: Metal/Corroded &
  worn), else Imported. Normal and ambient-occlusion maps are reported but
  not painted; images over 16 million pixels (8K) are refused, so import
  the 4K or smaller download. Re-importing a folder replaces its copy.
- **Smart materials on voxels:** the material library's **Smart
  materials (wear and dirt)** folder lists the 15 smart materials with
  their swatches and layers. In voxel Sculpt or Paint a click lays one over
  the whole sculpt on a worker (the status bar says when, and how long):
  edge wear, cavity dirt, top-down dust and thin areas follow the
  sculpt's own curvature, occlusion, normals and thickness, measured from
  the voxels. Colour, roughness and metallic change; emission, subsurface
  and detail stay. Fills with height (bricks, plaster, rust) lay it as
  relief finer than the voxels; relief you stamped stays where no height
  layer covers, but the relief of a smart material laid before is
  replaced. One Ctrl+Z takes it back, colour and relief together. The object remembers it (saved
  with the project), and **Re-apply ... to the new form** at the panel's
  foot lays it again after more sculpting. In Paint a click adds its layer
  stack, as Ctrl+E's browser does.
- **Stamp library panel:** thumbnails, folder chips from the stamps folder's
  subfolders, and type-to-search while it is open; a click or Enter picks,
  Escape clears the search and then closes, a press outside closes. Each
  thumbnail's licence badge steps the licence on click; the panel shows the
  chosen stamp's credit and the project's, with **Copy credits**. Enter applies;
  Escape or a right click cancels. Clicking elsewhere
  applies and starts the next stamp. Disable the option for apply-on-release.
  World-grid alignment retains world axes and snaps center/size to a
  zoom-dependent or typed step, with 15° turns. Enter reaches live placement
  and line/spline completion even with the Outliner open.
- **Voxel remesh:** Coarser/Finer and Ctrl+[/] adjust only a prospective size.
  Apply Voxel Remesh / Ctrl+R explicitly changes the grid, showing geometry
  and paint estimates. Heavy jobs need confirmation; oversized jobs are
  refused without replacing the current grid. Spatial paint transfers through
  the volume; undo/redo restores exact grid and paint, and save/reopen retains
  them. The brush minimum is 0.75 active voxels and follows applied grid
  changes, rather than the pending preview. See [painting/sculpting](painting-sculpting.md).
- **Voxel Paint:** the dedicated tool defaults to **Surface only**. Its
  switch appears before the material channels; disabling it exposes
  **Depth (brush radii)** for penetrating paint. Sculpt brushes retain their
  material behavior. See the [surface-paint report](VOXEL_SURFACE_PAINT_2026_11.md).
  The **Brush image** section also appears in Voxel Paint: an image masks
  the armed channels, and the height usages stamp it as custom surface
  relief (**Relief strength**, **Invert relief**, **Erase relief**). Relief
  only shades, needs no UVs and is kept on commit and save. See
  [brush images](BRUSH_IMAGES.md).
- **Texture brush presets and dynamics:** the Paint tab's **Brush** section
  holds **Brush preset** and **Save brush preset**. A foldable **Brush dynamics**
  section holds pressure to opacity and size, the pressure curve, scatter,
  dabs per step, and size, opacity, angle and colour jitter. See
  [PBR painting](PBR_PAINTING.md#brush-dynamics-and-presets).
- **Voxel Paint materials and patterns:** the Material menu's previews are
  sharp 128-pixel spheres. It lists the procedural library as "Library: …"
  materials; picking one selects it as the **Pattern**, which paints the
  material triplanar: colours into the voxels, height as relief centred on
  the surface (**Pattern height** turns the relief off, leaving colour,
  roughness and metallic). Picking a flat material clears the pattern. See
  [painting/sculpting](painting-sculpting.md).
- **Material library (`Ctrl+E` or the shelf's Material Library in Paint):**
  a title bar says a click adds the material as a layer, and its x button
  or Esc closes it. It opens beside the tool shelf with as many columns as
  fit before Properties. Sharp thumbnails, rendered at
  the cells' on-screen size and lit through their roughness and metallic
  maps. The mouse wheel scrolls it. Thumbnails render in the background, and
  are cached, so it never stalls the view.
- **Smoked glass:** flat panels remain the default preference. With Liquid
  Glass Interface enabled, content is prefiltered before broad separable
  diffusion. Blurred light stays color-aligned; frost suppresses edge lensing
  and the remaining clear component's dispersion. Defaults use full frost
  and zero color fringe; saved themes also use these revised optics. Text
  and controls remain sharp.

Large sculpt-brush reconstruction is still a performance bottleneck. Voxel
paint and remesh paint-transfer timings, including remaining overhead on broad
painted regions, are documented in the [Windows report](VOXEL_RESPONSIVENESS_2026_11.md).

## 2026-11-30: the compositor follows the selection

F12 opens the compositor editor under the render (F4 hides it for later
renders too), and opening the Compositor tab brings a kept render back above
it. The render shows the selected node's output, with header chips for its
outputs and Show Result; empty space or Composite shows the result. Every node
carries a live thumbnail of its output. Nothing needs a shortcut, and nothing
is added to the graph for a preview.

## 2026-11-29: compositing a kept render

Esc closes the F12 render view but keeps the image and stops its sampling;
Ctrl+F12 (Render > View Last Render) reopens it without tracing again. F4 in
the render view opens the compositor editor under the image, and keys go to
whichever of the two the pointer is over. Ctrl+Shift+click on a compositor node
wires it to a Viewer and shows that; clicking again steps through its outputs.

## 2026-11-26: chosen rows, sections and the panel divider

A chosen row in Properties (a material slot, a display mode, a stamp shape)
shows a firmer fill, a bright label and an accent icon; the accent bar at its
left edge is gone. Button and number-field labels are centred on the font's
line box rather than placed a fixed distance from the top. The Material and
Render tabs group their rows into softly filled cards, one per section
(Surface, Coat and Sheen, ...), with a gap between them; scrolling still
moves a row at a time. The Outliner and tool-shelf divider line runs the
full panel height; its drag target keeps a 4-pixel inset at each end.

Apply (`Ctrl+A`, or the Object and right-click menus: All, Rotation &
Scale, Scale, Location) bakes that part of the selected meshes' transforms
into their vertices and leaves the rest on the objects, so nothing moves on
screen; children are compensated, a mirroring scale keeps faces pointing
out, and the undo history names a geometry step "geometry change".

Object → Mirror (a submenu: Mirror X/Y/Z, Mirror Copy X/Y/Z, and an
**About:** row switching the plane between the selection's centre and the
world origin) reflects the selection, its children and selected collections'
members. Each mesh's geometry is reflected across its own axis nearest the
mirror's and its transform re-posed, so the result has a positive scale and
outward faces; lights, cameras and empties are re-posed across their X, which
keeps their forward and up axes mirrored. One undo step.

Frame Selected (numpad `.`, View menu or right-click) centres the object
where it is now, moved, turned and scaled, at a distance that fits it. The
mouse wheel zooms about the surface under the pointer, which stays put, so
the camera can come right up to the spot being painted or sculpted; over
empty space it zooms about the orbit centre. The orbit distance ranges from
0.0001 to 100000 units, with clip planes in proportion.

The lower-left transform readout shows only what the gesture changes: Move
its location and the distance moved, Rotate its rotation in degrees, Scale
its scale and size, under a title naming the gesture and its axis, with one
line of the keys that gesture takes. Values sit in X, Y and Z columns,
right-aligned and clipped to their column. The full table (size, centre,
location, rotation, scale) shows with bounding boxes (`B`) when nothing is
moving, and the voxel-remesh figures in their own section with the remesh
guide (`Ctrl+Shift+R`).

The status bar says `idle` instead of a frame rate while nothing is
happening: the loop then redraws at most every 100 ms to save power, and
the old counter showed that as a rate sinking from 60 to 10. Any input
wakes it at once.

## 2026-11-10: explicit unwrap choices and panel widths

UV Edit shows Strict Seam Unwrap (U), Smart UV Project (Alt+U), and Auto Chart
Unwrap (Shift+U), with descriptions of their cut rules on hover. The Object
menu and Ctrl+P search expose the same operations. Strict mode errors without
changing the layout when additional seams or mesh repair are needed; it never
adds automatic cuts. See [UV editing](UV_ATLAS_NOTES.md).

Drag the visible inner-edge grip of the Outliner or UV tool shelf to resize
it. Escape restores the starting width. View > Reset Panel Widths restores
360/240 logical-pixel defaults. Outliner widths range from 240–640 and shelf
widths from 160–420, with an additional limit to retain working canvas space.
Drawing, picking, the atlas position, and opposite handedness use these widths.
Normal-window preferences persist; hidden tests do not overwrite them.

## 2026-11-07: Z is up, as in Blender

Formwright stores and renders Y-up, but every axis the user sees or names is
Blender's Z-up frame: a stored point (x, y, z) is shown as (x, -z, y), the
same map the `.blend` import uses. That covers the X/Y/Z keys of Move,
Rotate and Scale and their gizmo, the move readout, the Object tab's
Location, Rotation and Scale fields, the transform HUD, sculpt and paint
symmetry, Alt+X/Y/Z symmetrize, the pose constraint and the radial axis.
R Z spins about the vertical. The helpers are in `viewport_common.hpp`
(`shown_from_stored`, `stored_axis`, `shown_frame`), and rotations convert
with `dcc::z_up_euler` and `dcc::y_up_euler`. Projects, the agent's stored
transforms and the renderers stay Y-up. The grid and the numpad views
already followed Blender.

Move typed values and readouts are in metres: scene units times
`scene.unit_scale`.

Scale draws the bounding box green while it grows and red while it shrinks,
over the grey box it started as, with the factor and the change in percent
(and the axis, if one is chosen) at the box's centre. Its colours and widths
are on the Lookdev page "Move, rotate and scale gizmos".

## 2026-11-06: Blender's number-field rules

Number fields in the workspace panels drag, snap and accept typing as
Blender's do. Shift makes a drag finer and Ctrl snaps it. A click types into
the field with its value selected, and Ctrl+click types immediately. Typed
values can be expressions. Over a field, Ctrl+C and Ctrl+V copy and paste its
value, Minus negates it, and Ctrl+wheel steps it. The rules are in
`dcc::NumberDrag`. Where they come from, and what is still missing, is in
[BUI_REFERENCE.md](BUI_REFERENCE.md).

## 2026-10-31: one node editor panel

World, Compositor and Shader are tabs on one panel (`src/viewport_node_editor.cpp`,
`NodeEditorKind`), with one bar, handle, height and colour picker: a hue and
saturation wheel, a value strip, and R, G and B bars whose numbers can be typed.
The Shader tab is the Shading mode; the others leave it.

## 2026-10-31: flat interface, one Tool tab

Panels are flat dark grey by default; View > Liquid Glass Interface switches
back, and the choice is kept in `flat_ui.txt` beside the UI zoom. Sculpt and
Paint work from the Properties panel's Tool tab, which opens as they begin:
Voxel/Surface, dyntopo detail, Brush/Stamp/Tube/Paint/Grab with stamp shapes, the brushes
two to a row, then every setting. The left shelf is UV Edit's only. The readout
(View > Detailed Tool Readout) is off by default and has no radius or strength
sliders; messages show at the foot of the view without it.
Brush icons are lit greyscale tiles (`scripts/clay_icons.py`), drawn untinted.

## 2026-10-27: visible workspace

The viewport now has File, Edit, Add, Object, View, Render and Help menus;
a mode dropdown; a contextual tool shelf in Sculpt, Paint and UV Edit
(brush icons and names in Sculpt, material channels in Paint); and an editable radius/strength/opacity strip.
The Properties panel has a vertical icon strip for Object, Tool, Material,
World and Render, with tooltips, an active marker and a section heading.
Object transforms drag or accept a typed value, with one undo step on
confirmation. Invalid values restore the previous transform. Tool and World
fields reuse the named property setters. Render rows reuse Render Settings.
Material channels enter the existing paint workflow on the selected mesh.

Right-click opens contextual actions, including on an outliner row;
right-drag still pans or adjusts brush size/strength. Actions unavailable in
the current mode are disabled with an explanation on hover. View can hide
Tools, Properties or the Outliner, and restore the detailed tool readout.
The outliner is narrower to leave room for the viewport and properties.
Search Commands accepts clicks as well as typing and Enter.

The subsequent integration pass puts one full-width glass header above the
whole workspace. The Outliner, tool shelf and Properties join a 96-pixel header directly,
with no external gutters. The side panels reach the window edges and status
bar; their connected edges are square. They share a glass tint and compact
text. The lower header controls have a 16-pixel bottom inset and 24-pixel
horizontal gaps. The header and side panels share flat glass: their surfaces continue behind
the header and omit rim lighting, outside shadow and edge lensing, so the
join cannot read as a gutter. Tree rows share the tool row height, selection accent and icon
size. The tree has a visible Find control and a short mouse hint instead of
the former navigation cheat sheet. Its draw, click, context-menu and scroll
coordinates use the same offset. Workspace controls, render controls,
dialog buttons and World editor chrome all use the existing liquid-glass
shader; authored swatches, ramps, sockets and rendered content keep their
colours. The existing Lookdev glass settings apply across these surfaces.
Object mode omits the tool shelf at the user's request; its former area
receives ordinary viewport input. The shelf preference is retained for
Sculpt, Paint and UV Edit.
The top-level File/Edit/Add/Object/View/Render/Help labels and Search sit
directly on the shared header, without individual glass tiles, bevels or
shadows. Controls now stay unfilled and show a thin flat outline on hover
or keyboard/numeric focus. Active tools and icon tabs use a simple accent
marker. Numeric labels and values remain in their existing aligned columns.
Raised glass is explicitly opt-in for selected Outliner items and floating
island/menu/dialog frames. Buttons and fields stay flat. Docked panels have
bevel, lensing and shadow only on the edge facing the viewport (Outliner
right, Properties left, mirrored for handedness); top joins stay flat.
Floating glass uses a larger curved corner radius and a smoothly blended
edge-direction field for its lensing/highlights. This avoids diagonal optical
facets where the old nearest-edge distance gradient switched axes. Attached
panels retain straight, gap-free joins.

Implementation: `src/viewport_workspace.cpp` and
`src/viewport_workspace_input.cpp`. The agent's `state.workspace` exposes
visible control labels, bounds, availability and numeric values so the actual
input paths can be checked. `scripts/verify_workspace_ui.py --dir DIR`
exercises an isolated running default scene. `panel.tools`,
`panel.properties` and `panel.tool_readout` are named agent properties.

The older batches below are historical planning, not restrictions on the
new visible-controls direction. Current behavior is summarized above; brush presets and a richer material-node
inspector remain separate follow-up work. Viewport object picking is implemented.

## Already shipped (do not rebuild)

These are in `main`. Later batches should call them, not replace them.

- **Everyday Outliner edits.** Active collection, drag to parent (the child's
  own transform changes to keep it still), `Shift+D` and `Ctrl+C`/`Ctrl+V` with
  copies holding their own geometry, the eye's Ctrl and Shift clicks, box
  select, `A`, `Alt+A`, `Ctrl+I`, `Ctrl+Shift+A`, `Ctrl+H`, `Ctrl+Shift+H`,
  `Alt+H`. Visibility and tree edits are one undo step each with
  `begin_undo_group`. A copy shares its source's materials, as Blender's
  Shift+D does; `Alt+D` is shadows here, not a linked duplicate.
- **Outliner columns and filters.** The funnel's popover switches columns and
  `dcc::outliner_view` builds the listed tree: a filtered row passes up what it
  holds, and sorted lists keep collections first. A left click in the view picks the
  nearest mesh; Selectable keeps a row out of that and of `A`, `Ctrl+I`, box
  select and select hierarchy, and a row's own click still selects it. Project format
  33 stores the flags; the filter choices last for the session.
- **Outliner model.** Links, the Scene Collection's row, instances and contents
  rows: `docs/OUTLINER_MODEL.md`. `visible[row]` stays the object, so a contents
  row or a linked row is that object's row with a kind and a holder.
- **Outliner modes and panes.** The first pane's View Layer stays the drawn tree
  with its drag and rename; every other mode, and the second pane in any mode,
  is rows of workspace controls built by `workspace_outliner_pane`. So the second
  pane selects, folds, filters on its own, has its eye and camera, renames on a
  double click, parents on a drag to a row's middle and reorders on a drag to
  its edge. There is no
  Library Overrides mode because Formwright has no library linking. A purge blanks
  a material or texture where it stands, since other things hold their indices.
- **Rename.** `F2` edits the outliner label in place, commits `RenameObject`,
  undoes with `Ctrl+Z`, and survives `.andcc` save/load via persistent IDs.
- **Project save/load.** `Ctrl+S` writes the editable preview scene (objects,
  collections, transforms, names, lights, cameras, paint stacks) to `.andcc`.
  `Ctrl+O` opens it. Geometry stays display-side; identity and transforms
  round-trip.
- **Add collection.** `Shift+A` → Collection creates an empty collection
  node in the outliner.
- **Change membership.** `Ctrl+M` opens "Move to Collection" and reparents
  the selection. Parent transforms already move children.
- **Add console.** `Shift+A` is a modal list (mesh, empty, collection, light,
  camera), not a general command line.
- **Sculpt brush palette.** `B` in sculpt lists brush *names* in a panel.
  There are no brush icons. Paint has no equivalent icon strip.
- **Outliner type icons.** Mesh, empty, light, and collection have atlas
  icons. Camera still uses the empty icon. Brushes are not in the atlas.

## Batch U1 (current): command palette

A terminal-style console that is the index of the viewport: type a name,
see the key, run the command.

**Done when** one overlay lists the commands a user actually needs (modes,
add, save/open, rename, outliner, sculpt/paint entry, brush names, shading,
help), filters as you type, shows each command's key binding, and running a
hit does the same work as the key. Someone who does not know `Y` can type
`sculpt` and enter sculpt mode. Escape closes it without quitting.

**In scope**

- One opener (`Ctrl+P`; `:` also opens it).
- Substring filter on command name and on the bound key text.
- At least: Object / UV Edit / Sculpt / Paint, Add, Save, Open, Rename,
  Outliner, shading, the current-mode brush list, Help.
- The same code path as the existing key handlers, not a second
  implementation of save or mode switch.
- A test that a known query (`sculpt`, `save`, `rename`) resolves to the
  shipped handler, and that an empty query still lists those commands.

**Out of scope**

- A full Unix shell or Python REPL.
- Binding every obscure key on day one; the palette grows as batches add
  commands.
- Historical restriction on persistent controls: superseded on 2026-10-27.
- Replacing F1; F1 stays the key cheat-sheet.

## Batch U2: compact mode switcher — shipped

The four top-level workspaces have a small centered switcher. It is not a tool
ribbon: mode-local brushes and operators remain contextual. Clicking a mode
uses the command-palette handler, so keyboard and visible navigation cannot
drift into different state transitions.

## Batch U3: sculpt and paint brush icons

The `B` palette (and paint's equivalent) is names in a list. It should
look like a set of tools when you open it, not like a permanent toolbar.

**Done when** every shipped sculpt brush (voxel and surface) and every paint
brush/channel entry shows a distinct icon in its palette, the active one is
marked, and a click still selects the same mode the number keys do. The
icons are readable at the palette's current slot size.

**In scope**

- Atlas icons for voxel sculpt modes, surface sculpt modes, and paint
  brushes/channels.
- Palette rows (sculpt `B`, and a paint equivalent if paint has no panel)
  draw the icon plus the name.
- Missing camera outliner icon can ride along if the atlas is being
  regenerated anyway.
- A structural test that each brush mode has a non-empty icon rect, and a
  click path that still sets `sculpt_brush.mode` / paint brush as today.

**Out of scope**

- User-authored brush-preset thumbnails (sculpt inventory, later).
- Alpha image thumbnails in the palette (sculpt batch 1 leftover).

## Batch U4: collection reorder and membership

You can create a collection and move objects into one. You cannot yet
order siblings or treat the tree as the place you organise the scene.

**Done when** a collection's children can be reordered, an object can be
parented to a collection or moved to the scene root without the add
console, the outliner order is what save/load restores, and parented
transforms still move children.

**In scope**

- Reorder siblings (keys and, if cheap, drag).
- Parent to collection / unparent to root from the outliner, including
  the existing `Ctrl+M` console.
- Persist order and parent indices through `.andcc`.
- Tests that a known tree round-trips order and membership.

**Out of scope**

- Nested collection *objects* as a new data type; the current
  collection-as-outliner-node is enough.
- Instancing, library overrides, or linking.

## Batch U5: Save As and the current file — shipped

Rename, Save, Open, and Save As work as keys and appear in the command
palette. Save As opens the platform file dialog, makes the chosen `.andcc`
path current, and the filename appears in the title/status line.

**Done:** Save As writes the same `.andcc` `Ctrl+S` writes, to a new path that
then becomes the current file. Rename still commits `RenameObject`.

**In scope**

- `Ctrl+Shift+S` or the palette's `Save As` command.
- Current filename in the status bar and window title.
- A test only if Save As is new; rename and project round-trip already exist.

**Out of scope**

- Autosave, crash recovery, or a project browser.
- A File menu or toolbar button.
- Replacing the `.andcc` format.

### Project path defaults

- Launching with `SCENE.andmesh`, `SCENE.obj`, or another supported scene file
  defaults the project to the same directory and basename with an `.andcc`
  extension.
- Launching without a scene starts an **Untitled** project. Its working copy
  and recovery copy live in `%LOCALAPPDATA%\Formwright\untitled`. The first
  `Ctrl+S` opens Save As in `Documents\Formwright`, so nothing is written to
  the folder the app was started from. Headless and agent sessions keep the
  old `formwright_project.andcc` in the working directory and never open a
  dialog.
- An untitled windowed session shows the welcome card after the splash
  (`src/viewport_welcome.cpp`). Saved projects and opened files are kept,
  newest first, in `%LOCALAPPDATA%\Formwright\recent_files.txt`.
  `FORMWRIGHT_SHOW_WELCOME=1` shows the card in a headless session, for
  screenshots.
- Simple interface and the quick-start tutorial live in
  `src/viewport_onboarding.cpp`. Agent and headless sessions always start in
  Full; `FORMWRIGHT_SIMPLE_UI=1` starts them in Simple, for screenshots.
- The quit prompt for an unsaved sculpt offers **Save first**, which saves
  the whole project (voxels and paint), not a bare OBJ.
- `Ctrl+S` writes the current path. `Ctrl+Shift+S` chooses a new path through
  the native Windows dialog or the Linux `zenity` save dialog.
- The command palette is opened with `Ctrl+P` or `:`; type `Save As` to invoke
  the same dialog without remembering the key binding.

### Collection transforms and World Editor shading menus

Selecting a collection and using G/R/S transforms its contents together,
including nested collections and linked members. Moving parents carry their
children once; locked and deleted objects are skipped. The gesture confirms
as one undo step and Escape restores every affected object.

The Z shading popup owns its clicks, number choices, arrow keys and Escape
above an open or maximized World Editor. Vulkan pipeline compilation runs in
background while CPU preview remains available, so starting path tracing does
not block editing while the driver prepares its renderer.

### Regular Paint coverage timing (2026-11-19)

`P` painting caches conservative UV coverage after the first landed flush.
Entering Paint on a dense object can incur a one-time index build. Shift+F9
synchronizes GPU work for diagnosis and changes where waits are charged; keep
it off for normal responsiveness comparisons. See
measurements and limits.

## 2026-11-27: one Paint tab

Painting used two Properties tabs that repeated each other: Layers (the stack,
the material, the channels, radius/hardness/opacity/spacing) and Tool (the
same channels and brush values, plus Brush image, presets and dynamics). The
user worked almost entirely in Layers and lost track of the brush image. Paint
now lists one **Paint** tab and no Tool tab; anything that opened Tool opens
Paint. In order: **Layers** (stack, then the selected layer), **Brush**
(radius, hardness, opacity, spacing, preset and Save, the folding **Brush
dynamics**, the folding **Brush image**), then **Material** (the brush
material, the channels with their arm switches, and the channel's colour or
value). The folded Brush image header always says what is loaded
(`Brush image: none`, or `rock.png · Height`), and the dynamics header what
pressure drives. Sculpt and Voxel Paint keep the Tool tab, drawing the same
Brush image rows from `brush_image_rows()`. In Sculpt the header reads
`Alpha: none` (or the file) at the top of the Tool tab, and **Alpha
library...** and **Load Alpha...** stay shown while it is folded, so stamping
detail with an alpha is found without a shortcut.
