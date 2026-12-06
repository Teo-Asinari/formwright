# Planar Cut

Select one mesh, then choose **Object → Planar Cut** (also on the UV Edit tool shelf),
or press **F3**, then **K**.

Drag a line across the mesh in the viewport. The highlighted intersection
previews a plane through that line. You can redraw the line before committing.
Press **Enter** to split into two independently selectable mesh objects, or
**Esc** to cancel. One undo restores the original mesh; redo restores the cut.
Press F3 to leave mesh component editing afterward.

Both halves are capped by default. **C** toggles caps. **X**, **Y**, or **Z**
constrains the plane's normal to that global axis; pressing that axis again
returns to a plane aligned with the drawn line. Z is the global vertical axis.

Existing surface UVs are retained and interpolated along the cut. Cap faces
receive new planar UVs and use the first material slot; their texture mapping
may need adjusting or unwrapping. Materials, parent, world-space placement and
flat/smooth shading are retained on both objects. Transform translations may
change to compensate for the new bounds-derived pivots.

Concave cross-sections and holes are supported. If a cut boundary is open,
branched or overlapping, or cap triangulation/seam validation fails, the tool
reports that specific failure before changing the mesh. A cap-generation
failure is not automatically a diagnosis that the source mesh is non-manifold. Capping does not repair unrelated holes elsewhere in an
already open mesh. Disable caps with C when intentionally cutting an open sheet.

Cuts run on a worker with stage progress. **Esc** cancels an active cut and
keeps the original mesh; closing the window also requests cancellation before
the normal unsaved-work handling. Cancellation is checked between batches and
triangulation stages. Geometry tests cover closure, winding,
volume conservation, UV interpolation, material attribution, oblique cuts,
existing edges/vertices, spheres, concave prisms and hollow cross-sections.
`scripts/verify_plane_cut.py` exercises preview, cancellation, constraints,
material/transform retention, undo/redo and save/reopen on an isolated test scene.

The cap builder simplifies numerically straight contour runs before
triangulation and restores their original ordered boundary points afterward.
Its boundary repair has bounded work and triangle growth, replacing the former
recursive triangle queue and all-points-per-edge searches. Dense regression
cases exercise 4,096 and 16,384 boundary points; the test executable also accepts
`SEGMENTS LAYERS` for larger synthetic cylinder benchmarks.

Validation on 2026-11-08: a native Windows cut of 1,081,344 triangles with
32,768 contour points completed in 1.25 s with a sampled peak process working
set of approximately 225 MiB. The full UI cut of a limb from a separate copy of
the user's project completed in 5.5 s, including scene buffer updates. Timings
depend on the mesh and include different amounts of work; these are regression
measurements, not a fixed latency guarantee.

Plane membership is retained from the clipping operation rather than inferred
again from rounded vertex coordinates. This avoids falsely open boundaries on
oblique cuts, especially for small meshes away from the origin. Regression
coverage includes translated cubes, a small offset sphere and the user's saved
front-limb geometry. This changes boundary bookkeeping without changing how surface positions and
UVs are interpolated.
