# Competitive landscape: voxel sculpting and PBR painting

Dated assessment, 2026-11-23. Competitors ship often; recheck before quoting
any of this publicly. Sources are listed at the end.

## Positioning claim

> Formwright is the only voxel sculptor that paints relief (normal and height)
> on the voxels, finer than the voxels themselves, and exports a game-ready
> asset in one action without touching UVs.

Do **not** claim that PBR painting on voxels is exclusive: 3DCoat has painted
colour, roughness and metallic on voxels since about 2022.

## Summary table

| Capability | Formwright | 3DCoat 2026 | Substance 3D Modeler | Blender |
|---|---|---|---|---|
| Sculpt a voxel volume (no topology) | Yes | Yes | Yes (voxel/SDF clay) | No: mesh only; voxel remesh rebuilds the mesh |
| Colour paint on the sculpt | Yes | Yes (per-voxel) | Vertex colour (v1.14+) | Vertex colour only |
| Roughness and metallic on the sculpt | Yes | Yes | No: basic PBR per layer, exported as material IDs | No |
| Normal and height channels on the sculpt | Yes | No: voxel paint ignores the depth channel | No | No |
| Relief finer than the sculpt resolution | Yes (relief paint) | No, until retopology and a Paint room pass | No | No |
| Paint layers and masks on the sculpt | Yes | Yes | Per-layer materials only | No |
| Layered PBR texturing at all | Yes, live on voxels | Paint room, on a UV mesh (30 channels, node texturing) | Hand-off to Substance Painter | CPU, one image at a time; layers need add-ons |
| UV-free path to a game-ready asset | Export for Engine: decimate, unwrap, bake, glTF in one action | Retopology, unwrap, bake, then refill layers in the Paint room | Export mesh, then UV and texture in Painter | Manual |

## Blender

Blender implements neither volumetric voxel sculpting nor GPU-resident,
layered, multi-channel PBR painting. Sculpting always operates on a mesh
(dynamic topology, multires; voxel remesh only rebuilds the mesh). Texture
painting is CPU-side and paints one image at a time.

The limits are architectural for third parties, not absolute for Blender
itself: Blender GPU painting adapter shows
that an add-on cannot feed a live GPU texture into Blender's material drawing,
and that a small maintained source patch would. Blender's roadmap was not
checked here.

## Substance 3D Modeler (Adobe)

- The former Oculus Medium, acquired by Adobe in 2019 and released as
  Substance 3D Modeler in 2022. Voxel/SDF clay sculpting.
- Not VR-only: a full desktop mode with mouse, keyboard and pen pressure; VR
  is optional. Some features remain VR-only (Freehand placement).
- Painting is vertex colour (v1.14 added colour while sculpting and texture
  support in the Paint tool; v1.15 made painted colour the default diffuse).
  PBR is basic, assigned per layer, and exported to Painter as material IDs.
- The intended pipeline is still Modeler, export, then Substance Painter.
- v1.18-1.22 (January to April 2025) change export, primitives and meshing
  speed (a faster meshing engine, a higher-quality export mesher, export
  polycount as a percentage, integrated-GPU support) but nothing in painting
  or materials. No auto-UV, baking or PBR channel painting.
- v1.22 (April 2025) is the latest version found. No release since then
  turned up, which suggests maintenance mode, but that is unconfirmed.
  These notes come from search summaries and press coverage; Adobe's help
  pages refused direct reads.

## 3DCoat (Pilgway)

- Mature voxel sculpting, plus surface mode and hybrid modelling.
- **Volumetric painting** stores paint in the voxels (not vertex colour):
  colour, gloss/roughness and metallic, with Photoshop-style layers, masks
  and smart materials, no UVs needed. Its own documentation states that
  volumetric painting ignores the smart materials' depth channel. The owner
  confirmed in the latest version that voxel paint offers only colour,
  roughness and metallic.
- **3DCoat 2026.11** (July 2026) adds non-destructive GPU node texturing,
  procedural smart materials and volumetric textures, procedural voxel
  sculpting patterns, 30 material channels and internal voxel lattices. The
  30 channels belong to the Paint room and node texturing (3DCoatTextura
  features), not to voxel painting. "Texturing while sculpting" is listed
  without detail.
- The documented route to a final asset is retopology, unwrap and bake, then
  refilling the layers in the Paint room at texture resolution.
- **Reliability:** the owner used 3DCoat for months and found it very buggy.
  That is first-hand experience, not yet recorded as reproducible cases;
  writing a few down would make it evidence and could seed Formwright
  regression tests.

## Where Formwright still has to prove itself

The comparison above is about what each tool can do, not how well. Before
claiming objective superiority, measure against 3DCoat on the same task:

- painting: stroke latency and rebuild time at high resolution, steps to
  finish a layered material;
- sculpting: stroke latency at matched detail, detail reachable per memory
  budget (high voxel density is an open roadmap item);
- the full sculpt, paint, Export for Engine path versus 3DCoat's retopology,
  bake and Paint room route, in time and in asset quality.

## Sources

- [3DCoat docs: Volumetric Painting](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/voxel-mode/volumetric-painting/) (page dated about 2022)
- [3DCoat docs: Voxel Tools](https://3dcoat.com/documentation/manual/workspaces-rooms/sculpt/voxel-mode/voxel-tools/)
- [3DCoat docs: Paint room](https://3dcoat.com/documentation/manual/workspaces-rooms/paint/)
- [3DCoat 2026 officially released](https://3dcoat.com/news/article/3dcoat-2026-officially-released/)
- [Digital Production: 3DCoat 2026.11 Lets the Nodes Loose](https://digitalproduction.com/2026/07/28/3dcoat-2026-11-lets-the-nodes-loose/)
- [Substance 3D Modeler FAQ](https://helpx.adobe.com/uk/substance-3d-modeler/getting-started/faq.html)
- [Substance 3D Modeler 2025 on Steam](https://store.steampowered.com/app/1745780/Substance_3D_Modeler_2025/)
- [Modeler placement modes](https://helpx.adobe.com/substance-3d-modeler/create-with-clay/placement-modes.html)
- Modeler release notes:
  [v1.5](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-archive/v1-5-release-notes.html),
  [v1.14](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-archive/v1-14-release-notes.html),
  [v1.15](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-archive/v1-15-release-notes.html),
  [v1.17](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-17-release-notes.html),
  [v1.19](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-19-release-notes.html),
  [beta 1.20.50](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/public-beta-archive/beta-1-20-50-release-notes.html),
  [v1.21](https://helpx.adobe.com/substance-3d-modeler/desktop/release-notes/v1-21-release-notes.html),
  [v1.22](https://helpx.adobe.com/substance-3d-modeler/release-notes/v1-22-release-notes.html)
- [CG Channel: Modeler 1.18](https://www.cgchannel.com/2025/01/adobe-releases-substance-3d-modeler-1-18/),
  [CG Channel: Modeler 1.22](https://www.cgchannel.com/2025/04/adobe-updates-substance-3d-modeler/),
  [80.lv: Modeler 1.22](https://80.lv/articles/substance-3d-modeler-s-public-beta-lets-you-sync-your-scene-with-ue5-using-connector-plug-in)
- [Modeler docs: Paint tool](https://helpx.adobe.com/substance-3d-modeler/desktop/create-with-clay/tools/paint-tool.html)
