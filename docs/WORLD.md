# World graph

The world -- what lights the scene and what is seen behind it -- as a node
graph edited in the World node editor or written as JSON. The graph is a JSON file beside the project, `<project>.world.json`
(for `sculpture.andcc`, `sculpture.world.json`). Describe the sky you want
and have the file written; Formwright reads it again whenever it changes.

- With **World: Auto** (Render Settings, Shift+F12, the default) the graph is
  used whenever the file exists; the other World choices still override it.
  World strength and rotation in Render Settings apply on top.
- It renders to the 360-degree panorama the Rendered viewport and the path
  tracer (Path Traced shading, F12) both light by; turn on **Background:
  World** to see it behind the scene.
- A graph that will not parse keeps the last good one and says why.
- Image paths are relative to the project's folder.
- The node editor panel (F4, its World tab) draws the graph as Blender's node editor would, and
  keeps where each node sits under a top-level `"layout"` (name to `[x, y]`);
  the renderer ignores it, and nodes without a place are laid out from the
  output leftward.
- Resting the mouse on a socket, a field or a node's header in the World
  editor shows a tooltip: what flows through the socket (Value, Vector or
  Color) and what it takes, what the node or setting is for, its default
  and slider range, and what it is linked from. The Add menu describes each
  node type the same way. The descriptions live with the node table
  (`src/world_graph.cpp`), so every type and parameter has one.

Values are linear: 1 is a white surface's brightness; the sun is tens of
thousands. Directions use elevation (degrees above the horizon) and azimuth
(degrees round from -Z, the default view's far side, toward +X).

## Format

```json
{
  "format": "formwright-world",
  "version": 1,
  "nodes": {
    "sky":   {"type": "sky", "sun_elevation": 12, "sun_azimuth": 60},
    "cover": {"type": "clouds", "input": "sky", "coverage": 0.45},
    "out":   {"type": "output", "input": "cover"}
  }
}
```

Each node has a name (its key), a `type` and parameters; inputs name other
nodes. Exactly one `output`.

### Sockets and outputs

As in Blender, a socket is a **Value** (one number, grey), a **Vector**
(a direction or coordinates, purple), a **Color** (linear RGB, yellow) or
a **Shader** (light, green). The World Output's Surface takes a Shader.
Some nodes have several outputs: a link names one as `"node:output"`, and a
bare `"node"` reads the first.

| Type | Outputs (the first is the default) |
| --- | --- |
| `noise` | `fac` Value, `color` Color (red is Fac, green and blue two more noises) |
| `voronoi` | `distance` Value, `color` Color (one a cell), `position` Vector (the nearest point) |
| `separate` | `x`, `y`, `z` Value; a bare link reads the node's `channel`, as files from before it had three do |
| `vector_math` | `vector` Vector, `value` Value (dot, length and distance; 0 for the others) |

Any output can feed any input. Into a Value input a Color becomes its
luminance (0.2126 R + 0.7152 G + 0.0722 B) and a Vector the average of its
components; a Value into a Color or Vector input is the same number in each
channel, and Color and Vector pass to each other as they are. A Color or
Value into a Shader input is light of that colour; a Shader into any other
input is ignored, as Blender ignores one, and the input keeps its own
value. The World editor draws a link that converts shading from one
socket's colour to the other's, and one it ignores red. An unknown output
is refused, naming those the node has. An unlinked Vector input shows X, Y
and Z fields, as in Blender.

### Groups

As in Blender, nodes can be gathered into a group and used as one node,
as many times as wanted. Groups sit under a top-level `"groups"`; each has
`inputs` and `outputs` (`name`, `socket` -- value, vector or color -- an
input's `default`, and an optional `description` the editor shows), its
own `nodes` and `layout`. Inside, a `group_input` node's outputs are the
group's inputs and the `group_output` node takes its outputs. A node of
type `group` uses one: its parameters are the group's inputs (a link, a
constant, or left out for the default), and `"node:output"` reads an
output.

```json
"groups": {
  "storm": {
    "inputs": [{"name": "sky", "socket": "color"},
               {"name": "coverage", "socket": "value", "default": 0.6}],
    "outputs": [{"name": "color", "socket": "color"}],
    "nodes": {
      "group_input": {"type": "group_input"},
      "cover": {"type": "cloud_volume", "input": "group_input:sky",
                "coverage": "group_input:coverage"},
      "group_output": {"type": "group_output", "color": "cover"}
    }
  }
},
"nodes": {
  "air": {"type": "gradient"},
  "rain": {"type": "group", "group": "storm", "sky": "air", "coverage": 0.8},
  "out": {"type": "output", "input": "rain:color"}
}
```

A group may use other groups, but not itself. The renderers never see a
group: before a graph is read each group node is replaced by its group's
nodes, named `instance/inner` -- so a message about a node inside one names
it that way.

In the World editor, Shift+click selects more than one node; **Ctrl+G**
groups them (links coming in become the group's inputs, links going out
its outputs), **Tab** enters the selected group node to edit its group and
leaves it again (Ctrl+Tab too), and **Ctrl+Alt+G** puts a group node's
nodes back in its place. Linking to the empty socket on Group Input or
Group Output adds an input or output, named and typed after what it was
linked to. Add > Group lists the file's groups.

### Editing

The World editor works as Blender's node editor does:

| Does | How |
| --- | --- |
| Select | Click a node; Shift+click adds or removes one; drag a box on the empty canvas, or B and drag (Shift adds to the selection, Ctrl takes away) |
| Move | Drag a node (every selected node moves with it), or G and click |
| Add | Shift+A or Add: a category's list, or type to search every node and group by name -- Up and Down pick, Enter adds |
| Duplicate | Shift+D: copies of the selected nodes, linked among themselves but not to the rest, following the mouse |
| Delete | X removes the selected nodes and their links; Ctrl+X dissolves them, linking what read each to what it read (its first linked input) |
| Cut links | Ctrl+right drag across them |
| Reroute | Shift+right drag across links: a reroute dot where the path crosses each, one for the links of each output |
| Mute | M: a muted node passes its first linked input through, drawn red over it; M again unmutes |
| Collapse | H: the node shrinks to its header, its linked sockets at its ends; H again opens it |
| Frame | Ctrl+J: a frame round the selected nodes, which they leave any other for. Drag its empty part to move it with its nodes; X with it picked removes it, its nodes staying |

In the file a muted node has `"mute": true` and a collapsed one
`"hide": true`; a reroute is a node of type `reroute` with an `input`; and
frames sit beside the nodes, under `"frames"`: `{"Frame": {"label":
"Frame", "nodes": ["a", "b"]}}`. Muted nodes and reroutes are taken out
before a graph is read -- what read one reads what it reads, or, when it
reads nothing, keeps its own value -- in groups as well. As in Blender,
an input left unlinked is black: an output, a ramp, a map range or a mix
can stand alone.

## Nodes

| Type | Parameters | Does |
| --- | --- | --- |
| `sky` | `sun_elevation` (30), `sun_azimuth` (45), `sun_size` (0.53 deg), `sun_intensity` (20), `air` (1), `dust` (1), `altitude` (200 m), `ground` [r,g,b] | A physical sky: single Rayleigh and Mie scattering through the atmosphere, so noon is blue overhead and a low sun turns the horizon red; with the sun's disc. `air` thickens the blue, `dust` the haze round the sun |
| `gradient` | `zenith`, `horizon`, `ground` [r,g,b], `sharpness` (0.55) | A plain sky: horizon colour blending to zenith above and ground below |
| `image` | `path`, `rotation` (deg), `strength` | An equirect panorama: Radiance `.hdr`, or PNG/JPEG |
| `skybox` | `faces` {`px`,`nx`,`py`,`ny`,`pz`,`nz`: paths} or `cross` (path), `strength` | Six cube faces, or one image as a horizontal cross (+Y above the second column; -X, +Z, +X, -Z across; -Y below) |
| `noise` | `scale` (4), `detail` (5 octaves), `roughness` (0.5), `distortion` (0), `seed` | Perlin fbm over the sphere, 0..1 grey |
| `voronoi` | `scale` (8), `seed` | Distance to the nearest cell point, 0..1 grey |
| `stars` | `input`, `density` (0.004), `brightness` (20), `size` (1), `seed` | Stars added over the input, above the horizon |
| `clouds` | `input`, `coverage` (0.5), `softness` (0.2), `scale` (1), `detail` (6), `brightness` (1.5), `color`, `shadow`, `sun_elevation`, `sun_azimuth`, `wind` [x,z], `seed` | A cloud layer overhead, lit from the sun's side (match the sky's sun), thinning at the horizon |
| `cloud_volume` | `input`, `coverage` (0.5), `contrast` (1), `density` (0.02), `base` (1500 m), `top` (4000 m), `scale` (3000 m), `billow` (0.5), `warp` (0), `detail` (5), `swirl` (0), `swirl_elevation`, `swirl_azimuth`, `swirl_radius`, `sun_elevation`, `sun_azimuth`, `sun_color`, `ambient`, `absorb` (0.5), `forward` (0.6), `distance` (50000 m), `steps` (48), `brightness` (1), `seed` | A ray-marched cloud slab over the input, which shows through its gaps and thin edges. `contrast` above 1 breaks an overcast sheet into banks with clear sky between |
| `sun` | `input`, `elevation`, `azimuth`, `size` (0.53 deg), `intensity` (50000), `color`, `glow` (0.5) | A sun disc and glow added over the input -- for gradient and image skies |
| `color_ramp` | `input`, `stops` [[position, [r,g,b]], ...] | Maps a grey input through colour stops |
| `elevation` | | 0 straight down, 0.5 at the horizon, 1 straight up: drive a `color_ramp` for custom gradients |
| `map_range` | `input`, `from_min`, `from_max`, `to_min`, `to_max`, `interpolation` (linear, stepped, smoothstep, smootherstep), `steps` (4), `clamp` (1) | Remaps values |
| `mix` | `a`, `b`, `fac` (each a node, a number or [r,g,b]), `blend` | mix, add, multiply, screen, overlay, subtract, darken, lighten |
| `rgb` | `color` | A constant colour |
| `output` | `input`, `strength` (1), `rotation` (deg) | The world |

Stars use fixed directions and angular sizes at every bake resolution. Subpixel
stars are filtered with brightness compensation rather than enlarged to a
panorama texel. In the viewport, live path tracing and F12 evaluate the
camera-visible World graph into a scene-linear image at the output film
resolution; lighting and secondary rays still use the environment panorama.
The sky image follows the render camera, rotation, strength and Is Camera Ray,
and is accumulated before denoising, compositing, tone mapping and export.
When the World shader cannot compile, the ordinary panorama remains the
fallback. The standalone render CLI still uses panoramas.

### Blender's other shader nodes

These have CPU and generated-GLSL implementations. The editor's primitives
(`math`, `vector_math`, `separate`, `combine`, `transform`, `swirl`, ...),
textures, color nodes and Vector Rotate now evaluate on both paths, including
secondary outputs and linked primitive inputs. A texture's `vector` is the
view direction unless linked. The shader color/strength/factor inputs also
read their linked values on CPU. This matches our GLSL definitions; it does
not assert numerical equality with Cycles. Legacy analytic sky/cloud effect
controls still use literal CPU parameters rather than every GPU field link.

| Type | Parameters | Outputs |
| --- | --- | --- |
| `gradient_texture` | `vector`, `gradient_type` (linear, quadratic, easing, diagonal, spherical, quadratic_sphere, radial) | `color`, `fac` |
| `wave` | `vector`, `wave_type` (bands, rings), `direction` (x, y, z, diagonal, spherical), `profile` (sine, saw, triangle), `scale` (5), `distortion` (0), `detail` (2), `detail_scale` (1), `detail_roughness` (0.5), `phase` (0) | `color`, `fac` |
| `magic` | `vector`, `depth` (2), `scale` (5), `distortion` (1) | `color`, `fac` |
| `checker` | `vector`, `color1`, `color2`, `scale` (5) | `color`, `fac` |
| `brick` | `vector`, `color1`, `color2`, `mortar`, `scale` (5), `mortar_size` (0.02), `mortar_smooth` (0.1), `bias` (0), `brick_width` (0.5), `row_height` (0.25), `offset` (0.5), `offset_frequency` (2), `squash` (1), `squash_frequency` (2) | `color`, `fac` |
| `white_noise` | `vector` | `value`, `color` |
| `invert` | `fac` (1), `input` | `color` |
| `gamma` | `input`, `gamma` (1) | `color` |
| `bright_contrast` | `input`, `bright` (0), `contrast` (0) | `color` |
| `rgb_to_bw` | `input` | `val` |
| `blackbody` | `temperature` (1500 K) | `color`, luminance 1 |
| `wavelength` | `wavelength` (500 nm) | `color` |
| `vector_rotate` | `vector`, `rotation_type` (axis_angle, x, y, z -- y is up), `center`, `axis` [0, 1, 0], `angle` (deg), `invert` (0) | `vector` |
| `background` | `color` [0.05, 0.05, 0.05], `strength` (1) | `background` Shader |
| `emission` | `color` [1, 1, 1], `strength` (1) | `emission` Shader -- in a world, the same light as Background |
| `add_shader` | `a`, `b` (Shaders) | `shader` |
| `mix_shader` | `fac` (0.5), `a`, `b` (Shaders) | `shader` |

### Curves

As in Blender, **RGB Curves** (`rgb_curves`) maps a colour through curves
and **Float Curve** (`float_curve`) a value through one. A curve is its
points, `[[x, y], ...]` in 0..1 (two or more; kept in order of x), joined
as smoothly as Blender's auto handles join them and flat past the first
and last; two points are a straight line, which is what a curve left out
is.

| Type | Parameters | Outputs |
| --- | --- | --- |
| `rgb_curves` | `fac` (1), `input` [1, 1, 1], `curves` {`c`, `r`, `g`, `b`: points} | `color`: `c` maps every channel, then `r`, `g` and `b` each map their own (as Blender's GPU code does); Factor blends from the input |
| `float_curve` | `fac` (1), `input` (1), `curve` (points) | `value`: the value through the curve, Factor blending |

```json
"grade": {"type": "rgb_curves", "input": "sky",
          "curves": {"c": [[0, 0], [0.25, 0.18], [0.75, 0.85], [1, 1]],
                     "b": [[0, 0.05], [1, 1]]}}
```

Both work on the CPU panorama and the GPU alike. In the World editor each
shows Blender's curve widget: click a point to pick it and drag it; click
on the curve, or Ctrl+click anywhere in the square, to add a point there;
the X button deletes the active point (a curve keeps two); its X and Y
show below, to drag or type; Backspace over the curve makes it straight
again. RGB Curves' C, R, G and B tabs choose the curve shown.

### Light Path

As in Blender, a **Light Path** node (`light_path`) tells the world seen
behind the scene from the light it casts: its `is_camera_ray` output (a
Value) is 1 where the camera looks at the world and 0 where the world
lights the scene. Mixing by it shows one sky and lights by another:

```json
"path": {"type": "light_path"},
"lit":  {"type": "sky", "sun_elevation": 20},
"seen": {"type": "gradient", "zenith": [0.02, 0.03, 0.06]},
"both": {"type": "mix", "a": "lit", "b": "seen", "fac": "path"},
"out":  {"type": "output", "input": "both"}
```

The renderers evaluate the world twice when a graph has one: the
Rendered view draws its background as camera rays see it and lights the
meshes by a panorama baked as the light; the path tracer (CPU and GPU) is
given both panoramas, camera rays that miss everything reading the first
and every bounce the second. Only Is Camera Ray is there: a world's
panorama cannot tell a diffuse bounce from a glossy one.

`clamp` takes `clamp_type` (minmax, or range, which swaps Min and Max when
Min is larger). `math`'s `op` is one of add, subtract, multiply, divide,
power, minimum, maximum, greater, greater_than, less_than, modulo, absolute,
negate, one_minus, sqrt, inverse_sqrt, exponent, logarithm, sign, round,
floor, ceil, truncate, fraction, snap, pingpong, sine, cosine, tangent,
arcsine, arccosine, arctangent, arctan2, sinh, cosh, tanh, radians, degrees;
`vector_math`'s one of add, subtract, multiply, divide, scale, dot, cross,
project, reflect, normalize, length, distance, snap, floor, ceil, modulo,
fraction, absolute, minimum, maximum, sine, cosine, tangent.

Examples: `resources/worlds/golden_hour.world.json`,
`resources/worlds/night.world.json`.

## Not yet

Fog, god rays and volumetric clouds that a camera can fly through are the
next steps (they need the path tracer to render volumes); so are helpers
for a modelled environment dome.

## Headless World rendering

`formwright_render` discovers `<scene>.world.json` beside the scene. The graph's
Output strength and rotation apply; the viewport's extra World UI settings
are not implicitly imported by the CLI. Use `--environment` to show the World
behind the scene; it lights the scene regardless of background visibility.

```sh
formwright_render scene.andcc image.exr --environment
formwright_render scene.andcc image.exr --world lighting.world.json --environment
formwright_render scene.andcc image.png --no-world
```

`--world` overrides discovery; `--no-world` uses the built-in procedural sky.
These options conflict if combined. Image paths resolve relative to the World
document. Invalid or unreadable World files abort before replacing the render.
A Light Path `is_camera_ray` split produces separate lighting and camera
panoramas. Other per-ray World classifications are not implemented. Output's
global rotation must be a constant number, since it defines the direction
used to evaluate the graph.

See [ray-tracing parity](RAY_TRACING_PARITY.md) for the larger Cycles gaps.
