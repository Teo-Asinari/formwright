# Shading workspace

The Shading mode is Blender's Shading workspace: Material Preview over a Shader
Editor for the active object's material slot. Selecting another object shows
its material; one with none gets a new one. Leaving the mode, or F4, restores
the previous shading and closes the editor. The view is moved up on entry so
the scene sits in the visible half, so orbiting pivots slightly below the old
centre until the mode is left.

Colour fields use HSV: hue in degrees, saturation from 0 to 1, and value
(brightness). Material and node fields accept values above 1 for HDR colours.
The node picker offers a hue/saturation wheel, a value strip, and H/S/V bars
with numbers you can click to type. Hue is remembered when saturation reaches
zero; hue and saturation are remembered when value reaches zero. Light
properties also use Hue, Saturation and Value.

## Storage

`<project>.shading.json` holds one graph per material name:

```json
{"format": "formwright-shading", "version": 1,
 "materials": {"Floor": {"nodes": {
   "Noise": {"type": "noise_texture", "scale": 8},
   "BSDF": {"type": "principled_bsdf", "base_color": "Noise:color"},
   "Out": {"type": "material_output", "surface": "BSDF"}}}}}
```

Links are written as in [`WORLD.md`](WORLD.md): `"node"` or `"node:output"`. A
material with no graph opens as a Principled BSDF with its current values and an
Image Texture per map. An image is a file, relative to the project, or `"#3"`
for scene texture 3.

## Baking

Every renderer reads a draw's six maps and BSDF values, so a graph is baked into
them: once a frame during a drag, at up to 256 pixels and smaller if the graph
is slow, then at the header's Bake size on a worker thread once it settles (a
new edit cancels that). Nothing here hashes the scene or uploads other maps, and
the surface in UV space is cached, so cost does not grow with the whole scene. Maps and values are saved in the project, so Rendered, the
path tracers and glTF export see the result. A scene map wired straight into a
Principled input is bound without resampling. Bakes never overwrite a texture
they did not make.

## Nodes

Input: Texture Coordinate, UV Map, Geometry, RGB, Value. Shader: Principled,
Diffuse, Glossy, Glass, Emission, Transparent, Mix Shader, Add Shader, Principled
Volume, Volume Scatter, Volume Absorption (on the Material Output's Volume). Texture:
Image, Noise, Voronoi, Checker, Gradient, Wave. Color: Mix Color, Invert, Gamma,
Brightness/Contrast, Hue/Saturation/Value, RGB Curves. Converter: Color Ramp,
Math, Map Range, Clamp, RGB to BW, Separate XYZ, Combine XYZ. Vector: Mapping,
Vector Math, Bump, Normal Map. Layout: Reroute.

## Where it differs from Blender

- Baked, not per-pixel: detail is limited by the Bake size, and a mesh needs UVs.
  Overlapping UVs share texels.
- View-dependent nodes (Fresnel, Layer Weight, Light Path) are absent: a bake
  has no view.
- Generated, Object and Geometry read the first object using the material; other
  users show that object's bake.
- Mixed shaders blend their inputs per texel rather than their closures. Only
  base colour, roughness, metallic, normal, emission and alpha vary per texel;
  transmission, IOR, coat, sheen, specular and subsurface take their average.
- Bump takes one UV unit as one scene unit.
- Noise follows Blender's algorithm but has not been compared with Blender's
  output. Node groups are not available here; `.blend` node trees are not
  imported as graphs.
