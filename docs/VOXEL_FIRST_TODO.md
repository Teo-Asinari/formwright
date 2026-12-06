# Voxel-first workflow: remaining work

Status as of 2026-11-22 (decimator added). The plan, with each step's acceptance criteria, is
[Voxel-first workflow](VOXEL_FIRST_WORKFLOW.md); the unwrap measurements are
in [UV unwrap baseline](UV_UNWRAP_BASELINE.md). This note lists only what is
left, in the agreed order.

## Done so far

- Step 1: relief paint, paint detail finer than the voxels.
- Flat voxel paint tints relief paint instead of painting its detail out.
- Join as Voxels keeps each part's detail; Ctrl+J chords reach Join.
- Voxel sculpts keep their voxels through moves, turns and even scales.
- Voxel paint shows live while sculpting a moved object (regression fix).
- Step 3, unwrap side: baseline measured; xatlas options swept (they cannot
  reach the targets); xatlas's origin-sliver bug fixed, in `Shift+U` too;
  `unwrap_merged` built -- 38-64% fewer islands than xatlas, no overlap,
  stretch within targets, about a second slower. Atlas fill trade-off
  accepted.
- Step 3, decimation: `decimate_mesh`, measured against voxel
  re-extraction and through a baked normal map.

## Step 3: export without hand-made UVs (about 50% done)

### Atlas fill: trade-off accepted (2026-11-22)

Merged charts fill 35-71% of the atlas, 0-10 points under plain xatlas on
organic meshes, so the 70% target is unmet. The limit is the merged charts'
shapes, not the packer. Accepted for now: fewer seams, slightly less fill.
If fill is wanted later, the two levers are a hole-filling packer (an
occupancy bitmap in `pack_charts_skyline`, `src/uv_pack.cpp`, about +5
points, uncertain) or compactness in merging (refusing merges that make a
chart long and irregular).

### Unwrap loose ends

- [ ] Find the bug in the patched xatlas quarter turn (patch 4 in
      `UV_ATLAS_NOTES.md`): a long thin chart overlapped its neighbours with
      rotation on. Rotation is off everywhere until then.
- [x] xatlas's own charting is most of the merged unwrap's time. Revisited
      on decimated meshes: axis seeds now merge better on smooth forms (see
      the seed choice under Decimation).
- [ ] Density spread on the creature is 0.20 octaves against xatlas's 0.10:
      check whether `max_density_spread` should be tighter.
- [ ] The UV seam relaxation band (`seam_rings`, 4) is untuned.

### Decimation (built and measured; unwrap re-measured on it)

- [x] A detail-keeping decimator: `decimate_mesh`
      (`src/mesh_decimate.cpp`), quadric error edge collapse keeping
      topology, borders and creases. Against voxel re-extraction at the same
      budget it keeps the shape about ten times better, and through a baked
      normal map stays within 0.3-1.6 degrees mean; 0.6-3 s for 211-603k
      triangles. See [Mesh decimation baseline](MESH_DECIMATE_BASELINE.md).
- [ ] Hard edges shade soft: smooth normals across creases leave a 95th
      percentile of 2-4 degrees on the kitbash. Split normals at creases
      if the export shows it.
- [ ] If export time matters: batched collapse passes or an indexed heap
      (the queue's stale entries are most of the time).
- [x] Re-run `dcc_uv_unwrap_bench` on truly decimated meshes
      (`--decimate N`): see "On decimated meshes" in the
      [unwrap baseline](UV_UNWRAP_BASELINE.md). It found and fixed a failure
      of the merged unwrap on sliver charts xatlas's packer drops.
- [x] Merge seeds: left to the user. Fewer-Islands Unwrap in the app asks
      smooth (axis seeds), bumpy (xatlas seeds) or try both and keep the
      one with fewer islands. The export will need a default or the same
      question.
- [ ] The merged unwrap misses the 3 s target at 20k triangles on the ring
      and rock (3.6-5.2 s); under 2.3 s at 10k with axis seeds.

### The one-action export (not started)

- [x] Wire `unwrap_merged` into the app as an unwrap command:
      **Fewer-Islands Unwrap** (UV shelf, right-click menu, palette), on a
      worker with progress and Esc, as Shift+U.
- [x] Wire it into the export: **Export for Engine** (File menu, palette)
      decimates the selected object to 20k triangles, unwraps it with
      Fewer-Islands Unwrap (asking smooth, bumpy or both), bakes base
      colour, roughness, metallic and normals from the full object (voxel
      paint and relief included) at 2048, and writes one textured glTF; the
      scene is untouched. 322k-triangle sculpt to glTF in 19 s. Since
      2026-11-25 it also writes AO (glTF occlusion, ORM) and a 16-bit
      height PNG beside the file.
- [x] **Game-Ready Copy** (File menu, palette): the same job, added to the
      scene as `<name>_game` beside the source (its transform and parent
      kept) instead of written out, so it can be painted at once; Paint
      now seeds its Base layer from every mapped channel, not only colour.
- [ ] Export for Engine writes one root node (the object's world pose,
      kept since 2026-11-25; a parent is not) and one material; emission
      bakes since 2026-11-25 (the map's peak becomes the material's
      emission strength, so bright glow keeps its hue). Budget and texture
      size are chosen in the dialog (5k-100k triangles, 1K-4K), done
      2026-11-24.
- [ ] Chain: decimate, automatic UVs, bake base colour, roughness, metallic
      and normals (voxel paint and relief paint; the bake pieces exist),
      write glTF and textures.
- [x] Pick the texture size from a target texel density: the texture row
      offers 256/m, 512/m and 1024/m beside 1K-4K (2026-11-25).
- [ ] Check that a paint session started after the bake keeps the applied
      maps as its bottom layer rather than starting blank over them; if
      blank, bring the bake in as the first paint layer. (It was blank for
      every channel but colour; Base now seeds from each mapped channel.
      Still to confirm in the app on a Game-Ready Copy.)
- [ ] Acceptance (from the plan): one action from a painted voxel sculpt to
      an engine-ready glTF; measured atlas fill; no visible seams at the
      chosen texel density.

### Later tier: legible per-part islands

- [ ] For assets that will be animated or hand painted: one island per
      part (kitbash parts, joins, or splits at concave creases and narrow
      necks), each cut where it shows least, flattened by Strict Seam
      Unwrap, then packed. Run it on the retopologized mesh.
- [ ] Depends on production retopology, a known gap in the roadmap.

## Step 4: smart materials on voxels (not started)

- [ ] Curvature, cavity, occlusion, orientation and thickness from the
      distance field.
- [ ] Apply the shipped smart materials as re-runnable fills into the
      voxels and the relief layer, so wear and dirt follow later sculpting.
- [ ] Settle how they stay editable (the plan proposes each smart material
      as one remembered, re-runnable fill, not a layer stack).

## Step 5: performance at high density (not started)

- [ ] Measure GPU chunk upload and draw at 256-384 voxels across.
- [ ] Speed up pattern painting at large brushes and densities.
- [ ] Bring entering and remeshing at high density (~0.9 s at 384) down, or
      off the interactive path.
- [ ] Benchmark relief paint against UV texture painting at matched texel
      density (see the plan's design notes); if relief is too slow, GPU
      dabs and fewer projections on near-flat surface.

## Smaller follow-ups

- [ ] An in-app agent check that paints on a moved object and confirms the
      paint shows live (the regression above had no automated test).
- [ ] In voxel sculpt, G, R and S still transform the object; consider
      blocking them, now that records follow the object's matrix correctly.
- [ ] Optional: carry grid frames over to surface sculpt sessions, which
      are still in world space.
