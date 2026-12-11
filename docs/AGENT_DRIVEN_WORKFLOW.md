# Agent-driven workflow

The aim: one installed build of Formwright, controllable as a whole from an
agent session, the way Blender can be scripted. It runs with a window while
the user sculpts and adds their brushstrokes and judgement, or `--headless`
when they are not there. Prompts become commands to that running build, and
the app is rebuilt only when a prompt needs a primitive that does not exist.

## How Blender does it, and what Formwright lacked

- **Blender:**
  - Every UI action is a registered operator (`bpy.ops`), and every setting
    a named property (`bpy.data`, RNA). The Python API is a thin layer over
    those two tables, so a script can do whatever the UI can.
  - It runs scripts headless with `blender --background --python`.
  - Live control of a running session from outside comes from add-ons, such
    as socket servers or MCP, that call into the same tables.
- **Formwright, before this:**
  - Actions were written inline in the key and mouse handlers, and settings
    were plain `Viewport` fields.
  - Only the transactional core (`formwright_cli --protocol`, the journal) and
    a few watched files (world graph, compositor, theme) could be reached
    from outside.
  - The `FORMWRIGHT_BENCH_*` variables were one-off hooks, each needing a
    rebuild and a restart.

## The approach: whole-app control first, then make it clean

1. **Input, so everything is controllable from the start.**
   - The agent presses keys, types, moves and clicks the mouse, and makes
     strokes.
   - All of it is injected as ordinary SDL events, through the same code a
     hand uses. Strokes go through session replay (docs/SESSION_FORMAT.md),
     so picking, spacing, pressure and undo all behave as they do by hand.
   - Screenshots and a `state` query show the agent what happened.
2. **Properties by name**, like Blender's RNA.
   - A table in `src/viewport_agent.cpp` lists the fields the agent can read
     and write by name.
   - Adding a setting takes one line.
3. **Named commands.**
   - The command palette's catalog (`viewport_command_catalog`) is a small
     operator registry, and the agent runs its entries by name.
   - Every key-bound action has a name in the keymap table
     (`include/dcc/viewport_keymap.hpp`), and a test keeps the table and the
     handlers in step.

Each step makes control more reliable. The first one alone already covers
everything the keyboard and mouse can do.

## The inbox (built: phase 1)

- **Where requests go.**
  - A JSON request dropped in `<dir>/inbox/<id>.json` is answered in
    `<dir>/outbox/<id>.json`.
  - `<dir>` is `%LOCALAPPDATA%\Formwright\agent`, or `agent-headless` for a
    `--headless` instance. `--agent DIR` overrides it.
  - Files are claimed by renaming them, so two instances never both run one
    request.
- **How they run.**
  - Requests run one at a time, between frames, on the main thread, one step
    a frame.
  - A request answers once its effects have been handled and drawn. A stroke
    answers once it has landed.
- **Format.**
  - A request is `{"version":1,"method":...,<args>}`.
  - A reply is `{"version":1,"id","method","ok","result"|"error"}`.
- **Coordinates** are screenshot pixels, with 0, 0 at the top left.
- **The client** is `scripts/formwright_agent.py`, which works from WSL into
  the Windows build:

  ```sh
  scripts/formwright_agent.py --headless launch /mnt/c/.../scene.andcc
  scripts/formwright_agent.py --headless methods
  scripts/formwright_agent.py --headless keys '{"keys":["y"]}'
  scripts/formwright_agent.py --headless stroke '{"strokes":[{"points":[[800,500,0.6],[900,520,1]]}]}'
  scripts/formwright_agent.py --headless screenshot   # reply has wsl_path
  ```

  Leave out `--headless` to drive the windowed instance the user is
  watching.

| Method | Does |
| --- | --- |
| `ping`, `methods`, `state` | Who is listening and which methods exist. `ping` also gives the last frame's CPU time in the scene, the UI and the rest (`scene_cpu_ms`, `ui_cpu_ms`, `other_cpu_ms`), and the slowest frame's since the last `ping` (`scene_cpu_peak`, `ui_cpu_peak`, `other_cpu_peak`), which catches a hitch during a drag or stroke; with `panel.properties_tab` (set) it times each Properties tab. `state` gives the mode, shading, camera, screen size, objects and selection, open panels, recent on-screen messages and RAM, and the live path trace as `trace`: `samples` so far, `image` (a count that moves on with each image a CPU denoiser publishes, so a caller can wait for the denoised one), and whether it runs on the GPU |
| `props`, `get`, `set` | Every setting a panel edits, by name (see Properties below). `props` lists each with its range or choices and value. `get` takes names or a prefix such as `"render."`. `set` applies values in order, as the panel would, undo included |
| `commands`, `command` | The palette's commands in the current mode, and the named key actions live now (`all: true` lists every one with its scope). `command` runs either by name; an action whose scope is not live is refused, naming the live ones |
| `keys`, `text` | Chords (`ctrl+shift+s`, `f12`, `tab`), one a frame, and typed text |
| `mouse` | `move`, `click`, `down`, `up`, `drag` (with steps), `wheel`, with `button` and `mods` |
| `stroke` | Strokes as `points` `[[x, y, pressure]]` over a `duration`, or `samples` exactly as a session records them. They run in the current mode, on the current object. Pass `brush: {"invert": true}` to subtract |
| `screenshot` | The next frame as a PNG; with `clean: true`, the scene alone, as `record` takes it |
| `record` | Every frame as `frame_NNNNNN.png` in a folder (`path`, or the inbox's `recordings`), with `frames.txt` giving each frame's milliseconds since the start, until `record` with `stop: true`. Headless runs are 1600 x 1000 unless `FORMWRIGHT_HEADLESS_SIZE` (for example `1920x1080`) says otherwise. For demo videos: frames are read back on the GL thread and encoded on workers. With `fps` (for example 30) each captured frame is a fixed 1/fps of the video's time: strokes replay and the tube advances on that clock, so the video plays smoothly however long a frame took to render. With `clean: true` each frame is the scene alone: taken before the interface is drawn, without the brush reticle, the tube's ghost, gizmos or mirror planes |
| `glide` | Eases the camera to `yaw`, `pitch`, `distance` and `target` over `frames`, one step a frame; or, with `poses` (`[[x, y, z, yaw, pitch, distance]]`), takes one pose a frame, as `scripts/render_session.py` does for a recorded orbit |
| `view_lock` | `on: true` shows the current view from then on while the working camera moves unseen, so strokes can be made from other angles in a single-angle video; `on: false` releases it |
| `wait` | Lets frames pass |
| `contributions` | The contribution log (see below): the latest entries (`limit`, 50) and totals by author and type |
| `propose`, `accept`, `reject` | Hold the agent's work as a proposal the user keeps or rejects; reject puts everything back (see below) |
| `open`, `quit` | Through the unsaved-work question; `force` skips it |

`state.paint_bake` exposes read-only bake diagnostics for workflow regressions:
cache validity, generation, source/target (`source` the object last baked
from, `bake_source` the one the next bake will use), undo/redo counts and
per-map size/hash/sample values. It never requests a bake. The sampling layout and
isolated benchmark procedure are documented in
[Asset workflow polish](ASSET_WORKFLOW_POLISH.md#reproduce-the-initial-bake-benchmark).

`state.sculpt` reports active and prospective voxel spacing, whether the
remesh preview is shown, geometry revision, active-grid brush bounds, spatial
paint sample count and paint hash. Reading it does not remesh or paint.
The dedicated Paint tool defaults to `voxel_paint.surface_only: true`.
Set it to false to use `voxel_paint.depth` (brush radii) for deep penetration;
that setting has no effect on material carried by sculpt brushes.
`sculpt.remesh_voxel_size` changes the **preview** through the same setter as
the Tool panel; it does not apply a grid change. Run the scoped
`sculpt.voxel_remesh` command (Ctrl+R) to apply, respecting confirmation and
workload limits. `snap.*`, `view.transform_handles`, `sculpt.stamp_grid`,
`sculpt.stamp_live_edit`, `sculpt.stamp_blend`, `sculpt.stamp_trail` and
`sculpt.stamp_trail_spacing` expose the corresponding (as do
`paint.resolution`, the size a mesh's first paint session starts at, and
`paint.image_normalize`, `paint.alpha_library` / `paint.alpha_library_add`,
which open the alpha library and add a folder to it, and
`paint.material_library` / `paint.material_library_search`, which open the
material library and type into its search, and `paint.import_texture_set`, a
folder path to import as a texture-set material, as **Import texture
folder...** does without its dialog; `sculpt.smart_material` lays a smart
material, by name, over the voxel sculpt, `sculpt.smart_material_busy` is
true while it is being laid, and `sculpt.reapply_smart_material` lays the
remembered one again)
visible controls; setting `sculpt.import_stamp` to a file path imports that
file as a stamp, as **Import part as stamp...** does.

For a disposable native Windows session, the input regression
`verify_voxel_remesh_preservation.py` covers preview-only sizing, confirmed
apply/refusal, paint restoration, save/reopen and minimum-radius strokes.
Reopening resets the camera: restore the test camera before reusing screen
coordinates. Use native Windows sessions for acceptance performance
measurements; see the [dated report](VOXEL_RESPONSIVENESS_2026_11.md).

## Properties (built: phase 2)

`src/viewport_agent_props.cpp` holds the table; adding a setting is one line
in its group.

| Prefix | Covers |
| --- | --- |
| `camera.`, `shading`, `exposure`, `panel.` | The orbit camera; shading; the outliner, memory, lookdev and World editor panels |
| `render.` | Render Settings (Shift+F12): tone map, exposure, denoisers, samples, resolution, camera, size, percent, GPU; `render.bounces.total/diffuse/glossy/transmission/transparent` take integer limits; `render.adaptive_sampling`, `render.noise_threshold` and `render.min_samples` control adaptation |
| `object.ray_camera/diffuse/glossy/transmission/shadow` | The active object's path-tracing visibility switches; edits support undo/redo |
| `world.` | Source, strength, rotation, background, exposure, HDRI path |
| `surface_brush.`, `voxel_brush.`, `sculpt.` | Brush mode, radius, strength, falloff, symmetry, radial, auto-masks, pressure, jitter, noise; tool, stroke, stamp |
| `paint.`, `layer.` | Brush and channel, colour, value; the active layer's opacity, visibility and blend (each an undo step) |
| `lookdev.<element>.` | Every Lookdev row but the logo's, written to `theme.json` as the panel writes it |

How each kind is set:
- Rows that are lists in the menu, such as the tone map, world source,
  camera and percent, take the value as the menu shows it. They are set by
  stepping the row as the arrow keys do, so their side effects are the
  menu's own.
- Choices are snake_case names, such as `clay_strips`, or an index.

`state` also lists the paint layers when a paint stack is open.

Known limits:
- Native file dialogs (Ctrl+O, Save As, loading an alpha) block the app, and
  headless nobody can answer them. Use `open` with a path; Save (Ctrl+S)
  needs no dialog.
- Hover effects follow the real cursor, not the agent's injected one.
- The wheel zooms toward the real cursor on SDL older than 2.26.

## Named key actions (built: phase 3)

`include/dcc/viewport_keymap.hpp` names every key the viewport binds: 411
actions, each with its chord, its scope and what it does, such as
`sculpt.radius_larger` (`.`, sculpt), `layer.new` (`ctrl+n`, paint_session),
`view.front` (`kp_1`, object) or `world.add_node` (`shift+a`, world_editor).

- **Scopes** are where a key applies: a mode (`sculpt_surface`, `paint`,
  `uv`), a panel (`outliner`, `lookdev`, `adjust`) or a modal state
  (`transform`, `text`). `state` lists the live ones as `keys_live`.
- **Running one.** `command {"name": "sculpt.radius_larger"}` presses its key
  once the scope is live, and refuses otherwise, because a key pressed in the
  wrong place does something else.
- **The handlers still act on keys.** The table names them; it does not
  replace the `if (key == ...)` chains.
- **tests/test_keymap.cpp** (`viewport.keymap`) holds the two together:
  - every key a handler in `src/` tests for is named in a scope that handler
    serves, so a binding added without a name fails;
  - every named key is tested for by a handler of its scope, so a stale name
    fails;
  - every named key that `keyboard_owner` routes reaches the owner its scope
    says, so a binding that can never fire fails.

  It checks keys, not each modifier combination: a new Shift+G next to a named
  G passes the first check. The third check is the one that sees modifiers.

Found by the third check and fixed:
- **Pose brush keys.** G, R, S, Shift+R, T and Shift+T went to the object
  transforms and the texel checker, so a weighted pose could never be moved.
- **Shift+S** (smooth the mask or the Pose weights) scaled the object
  instead.
- **Alt+J and Alt+Shift+J** (surface mud) reached nothing.
- **U while typing** a name, a search or a palette query unwrapped the
  selection; during a transform it did too.

Removed as unreachable:
- sculpt's P branches: P goes to Paint from sculpt, as a routing test
  requires. The README said P picks Pose there, and is corrected; the Pose
  brush is in the B palette.
- the outliner's U (show everything): U is unwrap with the outliner open, as
  another routing test requires.

## Contribution model (phase 4)

What the agent cannot do for the user is their taste and their hand, so the
work has to know which parts are theirs. Four steps, each built on the one
before:

1. **Contribution log (built).** `<project>.contrib.jsonl`, beside the
   project, always on and kept across sessions (src/viewport_contrib.cpp).
   One line per change, each saying who made it: `hand`, `agent`, or
   `replay` for a recorded session played back.
   - **Strokes**, sculpt or paint: mode, object, the whole brush, duration,
     and the screen box it covered. A stroke is the agent's when it came
     through the agent's replay or its mouse.
   - **Named key actions**, by name (`sculpt.radius_larger`), as pressed.
     The agent's own presses are told apart from the hand's.
   - **Agent requests** that change something with no key or stroke: `set`,
     `select`, `open`, a palette command, with their arguments.
   - Not logged: edits made by clicking and dragging the panels, and typing
     until it is committed.

   The `contributions` request returns the latest entries and totals by
   author and type; the file can also be read directly.
2. **Protected hand regions (built, surface sculpt).** What the hand
   sculpts is marked as the hand's, and the agent's strokes leave it exactly
   as it is.
   - **Marking.** A hand stroke marks every triangle it changed: those
     around a vertex it moved, and those dynamic topology made or rewired.
     The marks go in the stroke's own undo record. A recorded session played
     back is the hand's; the agent's strokes and drags mark nothing.
   - **Storage.** A flag per triangle beside face sets and hidden flags in
     `SurfaceMesh`: inherited by split halves, kept in the sculpt journal,
     carried out of the session in `SurfaceRegions` and the scene's draws,
     saved with the project (format 28), and reprojected through remesh and
     the voxel round trip, as the mask is.
   - **Protection.** While an agent stroke is open, nothing touching a marked
     triangle moves, and no split, collapse, flip or relaxation reaches it,
     whatever the brush. `stroke` and `mouse` take `protect: false` to lift
     it for one request.
   - **Seeing them.** `Alt+M` (`surface.hand_marks`) tints the marked area
     cool blue; `Ctrl+Alt+M` (`surface.clear_hand_marks`) clears it, one undo
     step. The sculpt panel counts the marked triangles.
   - **For the agent.** `state` gives each object's `hand_triangles` and
     `hand_fraction`, and, for the object being surface sculpted,
     `surface_hash` and `hand_hash`, to check what a stroke changed.
   - **Not covered:** voxel sculpt and paint; whole-surface operations
     (mesh filters, symmetrize, remesh) are not guarded; the hand's pose
     transforms and gestures do not mark.
3. **Proposals (built).** The agent's work between `propose` and `accept`
   or `reject` (src/viewport_proposal.cpp).
   - **`propose {"label"}`** keeps the state to go back to in
     `<project>.proposal/<id>.*`: the project as it stands, the World and
     compositor files beside it, every named setting, the mode, the object
     and the selection. A sculpt is committed first, as a save does, and
     taken up again on the same object; like a save, that drops the mask and
     the sculpt's undo history. Writing the project takes as long as a save.
   - **On screen**, a PROPOSAL badge names it until it is decided. **Enter**
     keeps it (`proposal.keep`) unless a console, a panel or a path is
     waiting for that Enter; **Ctrl+Backspace** rejects it
     (`proposal.reject`).
   - **`accept`** throws the saved state away.
   - **`reject`** copies the World and compositor files back, reopens the
     saved project as the user's own (the process leaves and comes back, as
     opening a file always has), and on its first frame selects, enters the
     mode and sets every setting as they were. Exact whatever was touched;
     undo history does not survive it, and the hand's own changes made
     while the proposal was open go back too. It answers before reopening;
     `ping` answers once the project is back.
   - **Logged:** each proposal opening and its outcome (`kept`, `rejected`),
     with who decided. For ten minutes after a keep, the hand's strokes and
     its named actions that change something carry `correction_of`: the
     proposal's id. Looking about (`view.`, `outliner.`, mode and UI keys)
     is not a correction. A recorded session played back counts as the
     hand's.
   - `state` gives the open `proposal`, or null.
4. **Taste profile.** A document the agent keeps from the log and the
   user's notes, and reads before working. No app code; see the procedure
   below.

### The taste profile

Two files, both plain markdown the user can read and edit:

- `<project>.taste.md`, beside the project: what holds for this piece.
- `%LOCALAPPDATA%\Formwright\taste.md`, shared: what has held across
  projects.

`scripts/formwright_taste.py PROJECT.andcc [--last N]` prints the evidence a
profile is written from, out of the project's contribution log:
- the sessions covered and the changes by author;
- the hand's strokes by mode and brush, with radius, strength, inversion,
  symmetry, duration and the objects they went on;
- the named actions the hand chose, marked as changes or as looking about;
- the settings the agent set and what else it did;
- each proposal, its outcome and who decided it, and the hand's corrections
  after each keep.

**At the start of a session** the agent reads the shared profile, then the
project's, before proposing anything:
- the user's own words in either file outrank everything inferred;
- the profile's brushes, sizes and settings are the defaults for the agent's
  proposals;
- what the profile says the user corrects or rejects, the agent does not
  propose again without asking.

**After a session** the agent runs `formwright_taste.py PROJECT --last 1` and
updates the project's profile:
- each observation names its evidence (session, counts) and how sure it is;
  one session is a hint, several that agree are a habit;
- a correction says more than a choice, and a choice more than a habit of
  the agent's;
- an observation contradicted by later sessions is changed, not stacked;
- the user's notes are quoted as written and never edited by the agent;
- a pattern that holds in two or more projects moves to the shared profile.

A profile has these sections:

```markdown
# Taste: <project>

## In their words
Notes the user wrote or said, quoted, with dates.

## How they sculpt and paint
Brushes, sizes and strengths, inversion and symmetry habits, where they
work by hand. Each line: the observation, its evidence, how sure.

## What they keep, reject and correct
Proposals by kind and outcome; what the corrections after a keep changed.

## Settings they settle on
Render, world, shading, lookdev: what the hand chose or kept.

## Open questions
What the evidence does not settle, to ask rather than guess.
```

## Phases

| Phase | Builds | Done when |
| --- | --- | --- |
| 1. Inbox, input, state | The inbox, keys, text, mouse, strokes, screenshot, `state`, a first property table, palette commands by name, `--headless`, and the Python client. | From WSL, the agent drives both a headless instance and the user's windowed one with no rebuild: changes mode, sculpts, sets the view, and gets screenshots back. |
| 2. Properties (built) | The property table covers render settings, world, lookdev, layers and brushes. The bench variables are now reachable as requests (shading, panels, background, F12 by key), and the variables stay for the bench script. | Any setting shown in a panel can be read and set by name. Not yet covered: per-layer mask stacks, fill and filter layer parameters, the sculpt panel's remesh and detail rows, the World editor's graph (edit `<project>.world.json` instead). |
| 3. Named key actions (built) | Every key-bound action has a name, a scope and a description in a keymap table; the agent runs them by name. | `commands` covers the keymap, and `viewport.keymap` fails when a handled key has no name. Keys still run their handlers directly; moving the handlers onto the table is not planned. |
| 4. Contribution model | The four steps above: the contribution log (built), protected hand regions, proposals, the taste profile. | The log attributes a session's strokes, actions and requests correctly; then each later step as it is built. |

Rebuild budget: one rebuild per phase. Between phases, a rebuild happens only
when a prompt needs something no request can reach. Each such gap is logged
in docs/OPEN_THREADS.md.

### Paint performance state

Read-only `state.paint_timing` reports the last completed stroke: `synchronized`,
`landed`, `resolution`, `coverage_build_ms`, `cpu_coverage`, `gpu_coverage`,
`strokes`, stage times (`coverage_ms`, `undo_ms`, `submit_ms`, `composite_ms`,
`total_ms`), `undo_wait_ms`, `undo_commit_ms` (the part of `undo_ms` spent
closing the stroke's record), `dabs`, `flushes` and `tiles`. Stroke accounting
includes its final frame and undo commit. Without synchronization these are CPU
elapsed times, not GPU completion times. With it (Shift+F9), `undo_wait_ms` is
the GPU work still queued when each tile capture began, finished first so that
`undo_ms` is the capture itself; it stays 0 otherwise. Private-session reproduction is documented in
regular Paint profiling.
