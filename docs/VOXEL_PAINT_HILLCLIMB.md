# Volumetric voxel paint hill-climb

Goal: 3DCoat-style volumetric painting in voxel sculpt mode. Colour,
roughness and metallic live in the volume, not on a surface. Carving reveals
what was painted inside, and added clay carries the brush's material.

Starting point: `src/voxel_material.cpp` (`SparseVoxelMaterial`), an unused
spike. It is a sparse 8^3-brick store of `VoxelPbr` (RGBA8, metallic,
roughness) keyed by voxel coordinate. It has a spherical `dab` with
penetration depth, undo/redo records and a versioned encode/decode. A missing
sample inherits the object's material.

Each step ends with a unit test and an in-app probe in `scripts/hc_voxel_paint/`
(hidden agent session on generated fixtures, never a live user session).

## Steps

1. **Session owns the material.** `SculptSession` holds a `SparseVoxelMaterial`.
   Material dabs go into the same stroke and undo record as density changes,
   so one Ctrl+Z takes back both. Changed chunks are reported, like density
   changes, so the viewport re-uploads only what moved.
2. **See it.** Each sculpt chunk gets per-vertex material sampled at the
   vertex (trilinear over present samples, else the object's material). The
   mesh shader reads it in place of the channel textures for the sculpt draw.
   Probe: a painted patch shows its colour in Material view.
3. **Paint brush.** A voxel Paint brush (palette and Tool tab) with colour,
   roughness, metallic and Depth (how far the paint soaks in, in brush radii).
   It reuses the paint colour picker. Probe: stroke, then the vertex colours
   under it match; undo restores them.
4. **Clay carries material.** Add-type brushes, stamps and tubes optionally
   write the current material into the cells they fill ("Paint with clay",
   off by default). Subtract never writes. Probe: carve into a deep-painted
   volume, then the new surface shows the interior colour.
5. **Persistence.** Saved in the project as a `Project::volumes` payload (the
   spike's encode), named in an extension block. Reopen gives identical
   samples. Survives voxel size changes by resampling.
6. **Into texture paint.** When the sculpt becomes a mesh (commit, remesh,
   retopo), bake the volume's colour, roughness and metallic into a paint
   layer on the result's UVs. Probe: the baked base colour matches the vertex
   colour at sampled points.

## Rules

- Build at low priority (`build_low.sh`: BelowNormal, 4 jobs), one session at
  a time.
- Older readers must skip new project data (an extension block, not a version
  bump).

## Log

- Steps 1-4 done (`probe_voxel_paint.py` passes):
  - The session stores material with shared undo.
  - Per-vertex display on sculpt chunks.
  - Paint tool: colour from the texture brush, roughness, metallic, Depth in brush radii (at most 3).
  - "Clay carries this material".
- Paint soaks in along the view direction. The voxel surface normal was not
  reliable enough to use as the axis.
- Probe pitfall: the organic fixture's high-poly twin encloses the low-poly
  mesh, so a carve shows the twin. Isolate the sculpt (/) first.
- Step 5 done, with a wider scope at the user's request: voxels are the
  stored form of a sculpt.
  - Y enters voxel sculpting; surface sculpting is D.
  - Each object keeps its volume and paint as a record. Re-entry reuses the
    record while the object's shape and transform are unchanged; otherwise it
    revoxelizes and resamples the paint.
  - The project stores the records as Project::volumes entries plus the
    "sculpt.voxel_records" extension block.
  - Older scripts that expect surface entry set `sculpt.voxel_default` false.
- Step 6 done (`probe_voxel_bake.py`).
  - The Bake tab's Base Color, Roughness and Metallic maps read the source
    object's voxel paint where it has some, and its material elsewhere
    (`BakeSurface::point_material`).
  - The paint follows the object's current transform.
  - Baked maps land where every bake's do: the low-poly's material and PNGs.
    Paint mode imports them as layers.
