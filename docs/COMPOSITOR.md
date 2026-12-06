# Compositor

Formwright' post-processing compositor has a node editor and a JSON document. The graph is a JSON file beside the project, named
`<project>.compositor.json` (for `sculpture.andcc`, `sculpture.compositor.json`).
Describe the look you want and have the file written; Formwright reads it
again whenever it changes.

- The World editor (F4) edits it too: **Show Compositor** in its header
  switches to this file, with the same keys as the world graph's (Shift+A
  adds and searches, M mutes, H collapses, Ctrl+J frames, Shift+right drag
  reroutes; Ctrl+G groups and Tab enters a group). Each change reaches the
  render view at once. The editor writes links as `"node:output"` and keeps
  where each node sits under `"layout"`; both forms of link are read.
- **F12** shows the result as the **Composite** view while a graph exists;
  **Tab** steps through Composite, Combined, Albedo, Normal and Depth.
- **F12 opens this editor under the image** (F4 hides or shows it, and the
  choice holds for later renders). Every edit recomposites the render already
  there, with no new samples. Keys go to the editor while the pointer is over
  it, and to the render otherwise.
- **Every node previews its output** in a small image above it, run on the
  render shrunk to 192 pixels (a Cryptomatte node previews black): the
  output last picked for it, else its first.
- **Click a node** and the render shows what it makes; nothing is added to
  the graph. Chips in the header pick between its outputs or Show Result;
  clicking empty space or Composite shows the result, and a Viewer shows
  itself. Ctrl+Shift+click still wires a Viewer, as in Blender.
- **Esc** closes the render and keeps it, its sampling stopped. Opening the
  Compositor tab, or **Ctrl+F12**, shows it again, so a look can be iterated
  on without rendering again.
- A graph that will not parse keeps the last good one on screen and puts the
  reason in the render view's status bar, naming the node and key.
- `formwright_render SCENE OUT.png --composite GRAPH.json` applies one headless.

The graph runs on the render's linear passes, after the denoiser and before
display exposure and the tone map (AgX, Filmic, Standard) -- where Blender's
compositor runs, before its view transform. Values are scene-linear: 1 is
diffuse white, highlights go above it.

## Format

```json
{
  "format": "formwright-compositor",
  "version": 1,
  "notes": "free text",
  "nodes": {
    "render": {"type": "render_layers"},
    "glow":   {"type": "glare", "input": "render", "threshold": 1, "size": 0.05},
    "out":    {"type": "composite", "input": "glow"}
  }
}
```

Each node has a name (its key), a `type`, and parameters. An image input
left unlinked is transparent black, as in Blender, so a node can stand
alone while it is being wired up. An image input
names another node, `"node"`, or one of a node's outputs, `"node.output"`;
`render_layers` offers `image`, `alpha`, `albedo`,
`normal` (-1..1), `depth` (distance from the camera) and additional passes
(below). Image also offers Alpha, and Z Combine offers Depth. Exactly one
`composite` node is the result. Nodes may be listed in any order; cycles,
unknown types, unknown parameters and values of the wrong kind are refused
with a message.

Sizes (`radius`, `size`, `max_blur`) are fractions of the image height, so a
graph looks the same at any resolution or resolution percentage.

## Passes

While a compositor graph exists, an F12 render records the passes Cycles
gives its compositor, in the CPU tracer and both GPU tracers alike; a
headless `--composite` render records them when the graph reads one. They
are `render_layers` outputs:

| Output | Blender's | Holds |
| --- | --- | --- |
| `emission` | Emit | Light the surfaces give, seen directly |
| `diffuse_direct`, `diffuse_indirect` | DiffDir, DiffInd | Light the diffuse, sheen and subsurface lobes reflect, straight from lights and the sky or after a bounce, divided by the diffuse colour |
| `diffuse_color` | DiffCol | What the diffuse lobes reflect |
| `glossy_direct`, `glossy_indirect` | GlossDir, GlossInd | The same for the specular, coat and transmission lobes, over the glossy colour |
| `glossy_color` | GlossCol | The specular and coat Fresnel at the view angle, plus what transmits |
| `ao` | AO | 1 where nothing lies within 10 units in a cosine-weighted direction |
| `mist` | Mist | 0 at 5 units from the camera, 1 at 30 and beyond (quadratic), 1 where nothing was hit |
| `object_index` | IndexOB | The object's place in the scene plus one; 0 for none |
| `material_index` | IndexMA | The material datablock's place plus one; 0 for none |

As in Cycles, `(direct + indirect) * color` per lobe, plus `emission`, is the
image (the noisy one: the denoiser runs on `image` alone), so a graph can
regrade or relight diffuse and glossy light apart. The light is split at
the first hit; transmission counts as glossy, where Blender has passes of
its own for it. The indices are the first sample's, as Blender's are, so
their edges are hard; `id_mask` with `anti_aliasing` softens them.

## Nodes

| Type | Parameters | Does |
| --- | --- | --- |
| `render_layers` | | The render; outputs `image`, `alpha`, `albedo`, `normal`, `depth` and the [passes](#passes) |
| `composite` | `input` | The result |
| `rgb` | `color` [r,g,b], `alpha` | A constant colour |
| `exposure` | `input`, `stops` | Multiplies by 2^stops |
| `brightness_contrast` | `input`, `bright` (added), `contrast` (-1..1) | Contrast as a power curve about scene-linear mid grey, 0.18, so shadows keep their detail |
| `gamma` | `input`, `gamma` | Raises each channel to a power |
| `hue_saturation_value` | `input`, `hue` (degrees), `saturation`, `value`, `fac` | Shifts hue, scales saturation and value |
| `color_balance` | `input`, `lift`, `gamma`, `gain` (each [r,g,b]), `fac` | Lift/gamma/gain grade |
| `curves` | `input`, `points`, `r`, `g`, `b` (each [[x,y],...]), `fac` | RGB curves, smooth through the points as Blender's are (the World graph's curves); `points` first, then each channel |
| `invert` | `input`, `fac` | 1 - colour |
| `map_range` | `input`, `from_min`, `from_max`, `to_min`, `to_max`, `clamp` | Remaps values; turns depth into a mask |
| `mix` | `a`, `b`, `fac`, `blend`, `clamp` | Blends b over a: mix, add, subtract, multiply, screen, overlay, soft_light, difference, darken, lighten, divide. `a`, `b` and `fac` take a node, a number or [r,g,b] |
| `alpha_over` | `input`, `background` (node or [r,g,b]) | Foreground over background by alpha |
| `blur` | `input`, `radius` | Gaussian blur |
| `sharpen` | `input`, `amount`, `radius` | Unsharp mask |
| `glare` | `input`, `mode` (bloom, fog_glow, streaks), `threshold`, `size`, `strength`, `streaks`, `angle` | Glow around highlights |
| `lens_distortion` | `input`, `distortion` (-0.5..0.5), `dispersion` | Barrel/pincushion and chromatic aberration |
| `vignette` | `input`, `amount`, `radius`, `softness`, `roundness` | Darkens toward the edges |
| `defocus` | `input`, `depth`, `focus`, `range`, `max_blur` | Depth of field from the depth pass; `focus` defaults to the depth at the centre |
| `film_grain` | `input`, `amount`, `seed` | Monochrome noise |
| `id_mask` | `input`, `index`, `anti_aliasing` | 1 where an index pass is `index`, else 0: one object or material's mask |

`resources/compositor/cinematic.compositor.json` is a worked example: bloom,
a teal-and-orange grade, contrast, a vignette and grain.

## Images, Viewer and File Output

Add **Image**, **Viewer** and **File Output** through Shift+A. Click an
Image's Path to browse; free text fields accept typing and Enter commits.
Paths resolve relative to the compositor document. Image reads PNG (including
16-bit), JPEG, BMP, TGA, Radiance HDR and scanline OpenEXR. `color_space` is
`auto`, `srgb`, `linear`, `data` or `ocio`; auto decodes bitmap sRGB and leaves
HDR/EXR linear. OCIO uses `ocio_config`, `input_space` and `working_space`.
`alpha_mode` is `auto`, `straight`, `premultiplied` or `ignore`; auto treats
EXR as associated alpha and bitmaps as straight alpha. For multilayer EXR,
`layer` names a channel prefix such as `ViewLayer.Combined`.
`fit` is `stretch`, `contain` or `cover` on the render canvas.

Each Viewer appears by name in F12's Output selector. It evaluates its own
branch without changing Composite. Ctrl+S saves the selected result. Normal
evaluation never writes File Outputs. Click **Write File Outputs** in F12 to
export all File Output branches, or pass `--write-outputs` to the render CLI.
File Output has `input`, `path` and `format` (`png8`, `png16`, `exr_half`,
`exr_float`). PNG uses display conversion; EXR stays scene-linear. Duplicate
destinations and mismatched file extensions are rejected before writing.
Each individual destination is replaced atomically; a set of outputs is not
one atomic transaction. See [render output](RENDER_OUTPUT.md).

```json
{"nodes": {
  "source": {"type":"image", "path":"plates/background.exr"},
  "inspect": {"type":"viewer", "input":"source"},
  "write": {"type":"file_output", "input":"source",
            "path":"exports/plate.exr", "format":"exr_float"},
  "out": {"type":"composite", "input":"source"}
}}
```

Create output directories before exporting. Images are loaded when the graph
is parsed; reload the graph after replacing a source file. Only the requested
Composite/Viewer/File Output dependencies are evaluated.

## Groups and utility nodes

Compositor groups use the World editor's document model: top-level `groups`,
`inputs`/`outputs` socket arrays, `group_input` and `group_output` nodes, and
instances with `type: "group"` and `group: "Name"`. Image sockets use
`socket: "color"`; nested groups are supported, with a depth limit of 16.
Instance-qualified names preserve independent links between instances.
Ctrl+G groups the selection, Tab enters, Ctrl+Tab exits, and Ctrl+Alt+G
ungroups. Undo/redo and JSON persistence use the same editor history.

| Node | Parameters and behavior |
| --- | --- |
| `transform` | `input`, pixel offsets `x`/`y` (right/down), clockwise `angle` in degrees, uniform `scale` (1). Center pivot, bilinear sampling, transparent outside. |
| `scale` | `input`, relative `x`/`y` factors (1), center pivot. |
| `crop` | `input`, normalized `min_x`, `min_y` (0), `max_x`, `max_y` (1); masks outside the rectangle. |
| `math` | `a`, `b` constants or image links; `operation`, optional `clamp`. Uses straight red values and outputs opaque grayscale. |
| `z_combine` | `a`, `b`, `depth_a`, `depth_b`; puts nearer coverage over farther coverage. `image` and physical `depth` outputs. |
| `denoise` | `input`, optional `albedo` and `normal`; actual OpenImageDenoise. Reports a missing runtime. Alpha is retained. |

Math supports add, subtract, multiply, divide, power, minimum, maximum,
less_than, greater_than, sine, cosine, absolute and sqrt. Invalid arithmetic
produces zero. Utility nodes keep the render canvas dimensions; Crop does not
resize it. Z Combine compares the supplied distance per pixel; it cannot
recover separate samples from antialiased depth boundaries. This is a
practical still-image subset, not Blender's full compositor node set.

## Cryptomatte

Enable **Cryptomatte: Object + Material** under Render Settings > Output
before rendering. A live `cryptomatte` node also enables capture when F12
starts. Six contributors per pixel are exported as three FLOAT RGBA rank
planes for each of `ViewLayer.CryptoObject` and `ViewLayer.CryptoMaterial`.
Capture retains every encountered contributor before choosing the six largest,
so late contributors retain their earlier coverage. Background contributes
zero coverage; alpha edges are sampled by the same camera paths as the image.

Multilayer EXR writes standard MurmurHash3 names, finite float IDs, manifests,
and `cryptomatte/<identifier>/name`, `hash`, `conversion`, `manifest` metadata.
Hash channels stay FLOAT even in a HALF color EXR. Capture works on CPU,
OpenGL and Vulkan tracers. GPU capture reads IDs after each sample and has a
readback/memory cost; it is optional. IDs are derived from object/material
names; renaming changes their IDs. Materials without an assigned datablock
have no material ID.

The `cryptomatte` node's `layer` is `object` or `material`. `selection` contains
exact names separated by newlines. Its grayscale output is summed fractional
coverage, usable as Mix's factor. An optional `path` reads rank channels and
manifests from an external EXR without image color conversion or alpha
multiplication. Empty Path uses the live render. External rank images are
resampled with nearest neighbors to preserve ID bits. There is no viewport
Cryptomatte eyedropper or asset layer yet.

```json
{"nodes": {
  "mask": {"type":"cryptomatte", "layer":"object", "selection":"Cube"},
  "out": {"type":"composite", "input":"mask"}
}}
```
