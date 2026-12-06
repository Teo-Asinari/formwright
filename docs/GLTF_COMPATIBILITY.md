# glTF 2.0 compatibility

Formwright reads `.gltf` and `.glb` through cgltf and writes self-contained glTF
2.0 files. Geometry is held baked into world space while you work, and each
object keeps the world matrix it was imported with (its rest matrix). Export
divides that back out: every node gets its own transform relative to its
parent, including any moves made in the viewport, and every mesh is written
in its node's local space, in the source file's units.

## Exact round trips

- triangle positions, normals, indices, and `TEXCOORD_0`;
- object names, parent/child hierarchy, and draw ownership;
- node transforms (translation, rotation, scale) and mesh-local vertices, with
  viewport moves composed in, written as a node `matrix`;
- the source file's units: import frames the scene into a unit volume and
  records the scale and origin it used, and export undoes them;
- base-color, metallic, and roughness scalar factors;
- RGBA8 base-color, normal, and emissive texture pixels;
- scalar roughness and metallic texture pixels, packed into glTF's standard G
  and B channels on export and split again on import;
- perspective vertical field of view and near/far clipping;
- camera and light orientation;
- directional, point, and spot light type, color and intensity (point and spot
  intensity is rescaled back from the framed units), and spot cone angles
  through `KHR_lights_punctual`;
- orthographic `xmag` and `ymag`, so a non-square frustum survives;
- texture sampler wrap and filter modes;
- alpha (the base colour factor's fourth component), `alphaMode` and
  `alphaCutoff`;
- emission colour and strength: `emissiveFactor` carries the colour up to 1
  and `KHR_materials_emissive_strength` the rest;
- `KHR_materials_transmission`, `KHR_materials_ior`,
  `KHR_materials_clearcoat`, `KHR_materials_sheen` and
  `KHR_materials_specular` factors, written only where a material differs
  from glTF's defaults.

PNG encoding is lossless. JSON glTF uses embedded data URIs; GLB uses aligned
image buffer views. Both forms are deterministic for the same snapshot.

## Preserved with a documented approximation

- Node transforms are written as a `matrix` rather than separate TRS fields,
  and are recomputed in double precision from the stored rest matrix, so
  values can differ from the source in the last float digit.
- A light or camera node is posed by its position and direction, which the
  fixture panel edits; its scale is carried over from its rest matrix. A
  sheared camera or light frame is not preserved.
- A mesh instanced by several nodes is imported as one copy per node, and is
  exported that way: the file grows, but each copy keeps its own transform.
- glTF's sheen is a colour; Formwright keeps a weight (its brightest
  channel) and a tint (the colour over it). Its specular factor is twice
  Blender's Specular IOR Level.
- The extensions' textures (transmission, clearcoat, sheen and specular
  maps) are not read; their factors are.
- `KHR_lights_punctual` has no area light and no light size: an area light
  is written as a point light of the same power, and a light's radius,
  a sun's angle and an area's shape and size are not written.
- Punctual-light intensity is copied numerically. Applications that interpret
  the glTF photometric units differently may display a different brightness.

## Rejected or unsupported

- A height texture has no core glTF material channel and makes export fail.
- Roughness and metallic maps with different dimensions make export fail rather
  than being resampled silently.
- Export rejects non-triangulated, overlapping, unowned, cyclic, out-of-range,
  or non-finite preview state before creating a file.
- A transform that cannot be inverted (a zero scale) makes export fail,
  because the mesh could not be expressed in its node's space.
- Animation, skins, morph targets, multiple UV sets, vertex colors, occlusion,
  volume, iridescence, anisotropy, material variants, and arbitrary
  extensions are not retained by the preview model.
- Missing external images are reported as import warnings and leave the affected
  channel unmapped; geometry import can still succeed.

Textures are limited to 4096 pixels per axis and 512 MiB of expanded export
images. These bounds are checked before PNG encoding.
