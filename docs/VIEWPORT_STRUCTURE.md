# Viewport structure: breakup versus decoupling

Dated assessment, 2026-11-23. Line counts are from that checkout; treat them
as a snapshot, not a current guarantee.

## Where the code stands

The viewport is already split across about 40 `src/viewport_*.cpp` files
(about 64k lines in total). The largest are `viewport_node_editor.cpp`
(about 6k lines) and `viewport_sculpt`, `viewport_events`, `viewport_paint`
and `viewport_render` (about 4k each).

Line count is not the real problem. Every one of those files works on one
`Viewport` struct declared in `src/viewport_app.hpp`: a 3.5k-line header with
about 1,900 member and declaration lines. Every viewport file can read and
change all of that state.

## Two different passes

- **Breakup pass:** moves code into more, smaller files. The structure is
  unchanged, because every function still reaches into the same `Viewport`.
  It helps navigation and diffs, and little else.
- **Decoupling pass:** changes who can touch what. Each part gets its own
  state and a narrow interface, so sculpt code cannot quietly depend on paint
  code's fields. Files may or may not change; the dependencies do.

Either can happen without the other. Splitting `viewport_sculpt.cpp` into five
files that all include `viewport_app.hpp` gives more files and the same
tangle. Moving sculpt state into a `SculptState` that only sculpt code
receives cleans up dependencies even if the file stays large. Decoupling
usually splits files as a side effect, but that is the result, not the goal.

## Decision: no breakup pass

A pure breakup pass is not worth scheduling:

- It leaves the coupling through `Viewport` in place, so nothing becomes
  easier to test or harder to break.
- Agents, which write most of this code, navigate by search; a 4k-line file
  costs them some extra reading, not mistakes.
- It is not what blocks current work (export quality, voxel smart materials,
  high-density performance).
- It churns the files under the most active development
  (`viewport_sculpt.cpp` had 43 commits in November 2026), and every
  regression has to be re-checked through the Windows-native test loop.

## Decoupling: worth doing, bit by bit

Decoupling is worth doing, but opportunistically, inside features already
being worked on, not as one sweep across the whole viewport. A sweep would
touch nearly every declaration in `viewport_app.hpp` mid-roadmap.

When a feature is getting real work anyway:

1. **Group its fields:** move them out of `Viewport` into a per-mode struct
   (sculpt, paint, bake, node editor, ...) with its own header.
2. **Pass only what is needed:** functions take the parts they use, not the
   whole `Viewport`.
3. **Pull out the algorithm:** move logic into a plain `include/dcc/` module
   that can be tested without the UI, leaving only input handling and drawing
   in the viewport. `voxel_sculpt`, `mesh_decimate` and `baking` already
   follow this pattern; copy it.

## Where structural work does pay off

- **Build times.** Every viewport file includes `viewport_app.hpp`, so
  touching it rebuilds all of them. On a laptop that builds at BelowNormal
  priority with `-Jobs 4`, narrower per-mode headers would save more than
  splitting `.cpp` files. Measure rebuild time after a header touch once; if
  it is a real cost, splitting `viewport_app.hpp` is the one structural change
  worth doing on purpose.
- **`viewport_node_editor.cpp`** is the best candidate for a real split: a
  node editor is a fairly self-contained widget with its own state.
