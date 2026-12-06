# Render output and color management

Render Settings (`Shift+F12`, or the Render tab) exposes **File format**:
PNG 8-bit, PNG 16-bit, OpenEXR Half, OpenEXR Float, and Multilayer Half/Float.
In F12, **Ctrl+S** writes `<project>_render.png` or `<project>_render.exr`.
A queued save completes when the render view closes too. A failed encode,
write or replacement preserves the earlier destination.

PNG exports use the selected display transform and straight alpha. **PNG
transparent** keeps coverage; turning it off flattens over the preview's canvas.
PNG16 quantizes the floating-point display result directly, without an 8-bit
intermediate. Normal and Depth PNGs use their diagnostic visualization, as the
render view does.

OpenEXR exports the scene-linear image with associated alpha, before exposure
and the display transform. HALF stores color with 16-bit floating-point
precision; FLOAT uses 32-bit. Data channels retain FLOAT in either mode.
Multilayer EXR includes Combined, the active Composite or Viewer result when present,
Albedo, Normal, Depth, emission, diffuse/glossy direct, indirect and color,
AO, Mist and object/material indices. Channel names use `ViewLayer.Pass.R`
(and G/B/A); Depth uses `ViewLayer.Depth.Z`, a physical distance independent
of coverage. Passes available for export are captured when F12 starts;
selecting Multilayer while F12 is open restarts it with pass capture enabled.
The files are scanline ZIP-compressed EXRs. Deep images and multipart files
are not implemented.

## Light-path controls

The Render section exposes **Total**, **Diffuse**, **Glossy**, **Transmission**
and **Transparent bounces**. They apply to live Path Traced preview and F12;
changing one restarts accumulation. Settings persist in the optional
`light_paths` object in `<project>.render.json`, with keys `total`, `diffuse`,
`glossy`, `transmission` and `transparent`. Older settings retain defaults.

Total and each scattering limit default to 8, with a range of 0–64. Total
counts scattering events after the camera hits a surface: **0 still renders
camera emission and direct lighting**. Each continuation consumes its selected
sampling strategy's diffuse, glossy or transmission budget as well as the
total budget. Refraction is transmission; reflection from glass is glossy;
coat is glossy, sheen and subsurface exits are diffuse. Mixed BSDF evaluation
retains the existing mixture weights. This does not establish numerical
agreement with Cycles' closures. Previously, total counted surface visits,
so the same number now permits one additional scattering event.

Transparent defaults to 64 and accepts 0–1024. It counts alpha passthroughs
separately across the path; shadow rays have their own allowance. Exhausting
it stops the ray. Geometry hidden for a ray is rejected by traversal and
consumes neither a scattering bounce nor a transparency passthrough.

Object Properties has **Ray Visibility** switches for Camera, Diffuse, Glossy,
Transmission and Shadow. Restrictions apply through the primary parent chain
and collection instancers, combine with the source geometry's restrictions,
and survive realization. Edits support undo/redo. Projects store them in
format 35; older projects default to all rays visible. Modern `.blend`
object visibility flags import too. The standalone `.andmesh` snapshot and
raster Rendered shading do not carry these path-tracing controls. Volume-ray
visibility awaits volume transport.

The renderer CLI accepts `--bounces`, `--diffuse-bounces`, `--glossy-bounces`,
`--transmission-bounces` and `--transparent-bounces`, each followed by an
integer. It uses explicit options and defaults, rather than implicitly loading
the viewport render preferences. For example:

```sh
formwright_render scene.andcc direct.exr --bounces 0
formwright_render scene.andcc glass.exr --bounces 12 \
  --diffuse-bounces 4 --glossy-bounces 8 --transmission-bounces 12 \
  --transparent-bounces 128
```

## Adaptive sampling

**Adaptive sampling** in Render Settings is opt-in. **Noise threshold** defaults
to 0.01 and **Minimum samples** to 64. The existing render/viewport sample
setting remains the hard maximum; a maximum below the minimum simply uses its
full budget. Threshold accepts positive values through 1 (the UI starts at
0.0001); minimum accepts 16–4096. Settings persist with the light-path controls
as `adaptive`, `noise_threshold` and `min_samples` in `.render.json`.

CPU, OpenGL and Vulkan skip pixels after convergence. Checks run every eight
passes after warm-up, and require two successful checks across a pixel and its
3×3 neighborhood. They use luminance standard error, coverage uncertainty and
recent RGB drift, before denoising. Relative RGB/luminance tests use a 0.1
scene-linear floor near black; coverage uses an absolute threshold. This is
Formwright' convergence heuristic, not Cycles' adaptive algorithm or a guarantee
that rare light paths have been found. Lower thresholds and higher minimums
are useful for difficult indirect lighting. Fixed sampling remains available.

The F12 footer reports active pixels. Rendering finishes when every pixel
settles or the maximum budget is reached. Preview, denoising, passes, EXR and Cryptomatte normalize by actual per-pixel
counts; settled pixels do not darken as their neighbors continue. Scene, camera and sampling changes restart
accumulation. API clients must reset their film before changing sampling
settings, and use `trace_pixel_samples()` instead of assuming `film.samples`
is every pixel's count; the latter counts completed passes.

Without Cryptomatte, OpenGL and Vulkan keep convergence candidates, RGB
history, stability and stopped-sample counts on the GPU. Each check reads
back only the active-pixel counter. Vulkan copies the mask through a shared
GPU buffer and batches samples up to each eight-sample check boundary. Film
readback for saving/publication still includes exact per-pixel counts.
Cryptomatte retains the CPU convergence scheduler and per-sample collection.
GPU convergence needs about 44 additional bytes per pixel plus Vulkan's
four-byte mask buffer. Small renders can still pay more scheduling overhead
than they save; fewer traced samples alone do not establish a speedup.
See performance checkpoints.

```sh
formwright_render scene.andcc adaptive.exr --samples 512 \
  --adaptive-threshold 0.01 --adaptive-min-samples 64
```

`--adaptive-threshold 0` disables adaptation. The CLI reports completed passes,
actual camera samples and remaining active pixels. CLI options remain explicit
and do not implicitly load the viewport's render settings.

## Emission sampling

Emissive surfaces are lights. At each shading point the CPU, OpenGL and
Vulkan tracers draw one emissive triangle by power: the luminance of its
emission times its area, with a textured emission's mean colour. They then
draw a point on that triangle evenly over the solid angle it fills (Arvo's
spherical-triangle method). Triangles that fill very little or nearly half
the view are drawn over their area instead, using pbrt-v4's bounds. Both
faces emit. A BSDF ray that meets an emitter is weighted against this with
MIS, so neither strategy counts its light twice.

Each material's **Emission Sampling** (Material tab, under Emission; from
`.blend`, Cycles' `material.cycles.emission_sampling`) chooses which faces
light samples aim at:
- **None**: neither face.
- **Front**: the side the triangle's normal points to.
- **Back**: the other side.
- **Both**: both sides.
- **Auto** (the default): both faces when the emission (colour times
  strength, an emission map counting as 1) is brighter than 0.5, and
  neither otherwise, as Cycles decides.

Both faces still emit. A face that is not sampled is found only by BSDF
rays, so the choice changes noise, not the image. A one-sided emitter's
light-tree cone is one-sided too.

Like the other lights, this is direct light. It reaches a receiver at
**Max bounces** 0 and when the diffuse, glossy or transmission budget is
spent. Two kinds of emitter are left out, so only the rays that meet them
find their light: an alpha material, which a ray may pass through, and an
object hidden from diffuse, glossy or transmission rays.

With the light tree off, emitters are chosen by power alone; see
[Light tree](#light-tree) for the default. For comparison, the renderer can
switch the sampling off:

```sh
formwright_render scene.andcc lamp.exr --no-emission-sampling
```

## Area lights and the lens

A rectangle or square area light is drawn evenly over the solid angle it
fills, using Urena, Fajardo and King's spherical rectangles, as Cycles
does. This keeps a panel close to a surface from being noisy. Disks,
ellipses, sheared panels, and panels that fill very little or nearly half
the view are drawn over their area. The BSDF's rays are weighted against
the same density.

A camera with depth of field on has Blender's lens:
- **Blades**: fewer than 3 is a round aperture; 3 or more is a regular
  polygon with its corners on the aperture's circle.
- **Rotation** turns the polygon.
- **Ratio** narrows the lens across the frame (its width over the ratio) for
  anamorphic bokeh.
- **Focus on** names an object. The focus distance is then the distance
  along the view to that object's origin, taken when each render starts, so
  it follows the object as it moves. The origin is an imported object's
  own, or the centre of the geometry an object was made with.

Each of these is in the camera panel and read from `.blend`.

## Light tree

The light tree is on by default, as in Cycles. It holds point, spot, sphere
and area lights and the sampled emissive triangles in one BVH. Each node
bounds where its emitters are, which way they face (an orientation cone) and
their power. At each shading point the tracers descend it once, choosing
each child in proportion to its importance: power times the bounded cosines
at the receiver and at the emitters, over the squared distance. The leaf
reached is the one light sampled there. The tree is built by the surface
area orientation heuristic (Conty Estevez & Kulla 2018). Suns stay outside
it and are sampled at every point, and the environment is unchanged.

A BSDF ray that meets a light or emitter recomputes that chance from the
point it left, walking from the emitter's leaf to the root, so the MIS
weights match the sampling exactly. CPU, OpenGL and Vulkan share the layout:
the GPU reads the nodes from the end of its light table.

One sample per point means a scene with a few bright lights can be noisier
than sampling every light, which was the behaviour before C5. Cycles makes
the same trade. The tree has no adaptive splitting. Turn it off to compare,
which also returns emitters to the by-power choice:

```sh
formwright_render scene.andcc lamps.exr --no-light-tree
```

## Shadow catcher

**Shadow Catcher** (Object tab, under Ray Visibility; the agent's
`object.shadow_catcher`; Blender's object flag on `.blend` import) makes an
object show only the shadows that other objects cast on it. It is saved in
the project's object flags. CPU, OpenGL and Vulkan treat it the same way.

1. At a camera ray's first catcher, the direct light reaching the catcher is
   estimated once, by light sampling. Each sample's shadow ray is traced
   twice: with every object in the way, then with only catchers in the way.
   The second uses a ray type every other triangle hides from. The ratio of
   the two luminances is the share of light the other objects leave.
2. The camera ray continues through the catcher. Colour, passes and alpha are
   multiplied by that share, and alpha becomes (1 − share) + alpha behind ×
   share.

With a transparent film, the catcher is a black shadow with alpha over
nothing, ready to composite over a plate. With the background shown, it is
the background darkened by the shadow.

Unlike Cycles, the catcher does not keep indirect light or reflections from
the other objects, or their colour bleeding onto it: only the shadow from
direct light, including lights, emitters and the environment. Only the
first catcher a camera ray meets is caught. There are no separate Shadow
Catcher passes.

## Volumes

A material can fill its inside with a volume (`VolumeInputs`, project
format 36). It follows Blender's Principled Volume with uniform density:
scattering is density × color, and extinction is density × (color + (1 −
color)(1 − √absorption color)). Anisotropy is a Henyey-Greenstein g, and
emission is strength × color per unit length. A material with no surface
(`surface` false) is like one with only a Volume output: rays cross its
boundary untouched.

The CPU, OpenGL and Vulkan tracers render volumes alike; the GPU reads each
material's coefficients from three more texels of its material table. Rays
keep the volumes they are
in; overlapping volumes add. Inside a volume, each stretch adds its emission
analytically, then samples a scattering distance. A scattering point gets
direct light from every light, the emitters and the light tree, with MIS
against phase sampling. Shadow rays are attenuated by the volumes they cross
rather than stopped at their boundaries. `volume_bounces` (`--volume-bounces`)
defaults to 0, as in Cycles: single scattering.

Volumes are made in the Material tab's Volume section, with Surface
On/Off, Density, Volume Color, Absorption Color, Anisotropy and emission.
They can also be made in the Shader Editor with Principled Volume, Volume
Scatter, Volume Absorption, Emission, and Mix or Add Shader on the Material
Output's Volume socket. A lone Principled Volume keeps its own values. A
combination is stored as the Principled Volume that scatters and absorbs
the same (`volume_from_coefficients`), and linked inputs take their average
over the surface. `.blend` import reads the same nodes. **Volume bounces**
is in the Render panel. The rasterized Rendered shading shows a volume-only
material as a dithered, translucent shell of its colour; only Path Traced
and F12 render the volume.

Not yet done: a world volume; varying density (textures,
VDB); a camera starting inside a volume; volume passes (volume light counts
as diffuse); and hiding objects from volume rays.

### Spent budgets and MIS

A light sample is weighted only against the BSDF samples the path can
continue: those of the lobes whose ray type still has budget. A BSDF hit is
weighted by `p_B p_C / (p_C² + p_L²)`, where `p_B` is the density the sample
was divided by, `p_C` the part of it that could continue, and `p_L` the light
sample's density. The two weights sum to one. Before C4, the light sample
always assumed the whole BSDF competed. As a result, a spent diffuse budget
removed the diffuse share of area, sphere and sun-disc lights, which darkened
direct light. Light that only bounces find, such as emitters with sampling
off, is still cut by the budgets.

## OpenColorIO

The Color Management section has **OCIO config**, **Input color space**,
**Display**, **View transform**, **Look**, and **Reload OCIO**. Load a `.ocio`
configuration, choose the source space describing the renderer's linear RGB,
and select a display and view from that configuration. The renderer's RGB
primaries are Rec.709/sRGB; select the corresponding *linear* space in a config
that uses another scene-linear working space. Input defaults to the config's
`scene_linear` role. The config and its referenced LUT files must remain
available.

Exposure is applied to straight scene-linear RGB before the OCIO processor.
The processor includes display encoding: another sRGB transfer is not added.
The default Look uses the config's view look; selecting a named Look overrides
it, while **None** bypasses looks. Coverage alpha is preserved. The same CPU
processor resolves Path Traced preview, F12 and PNG output, including GPU-traced
films. EXR bypasses it. Raster Rendered shading still uses its existing tone
mapping. Without an OCIO configuration, the existing Standard/Filmic/AgX fits
remain available; these fits are not Blender's complete OCIO configuration.

Format and OCIO choices persist beside the project as `<project>.render.json`.
Relative config paths are resolved against that file. External edits reload;
invalid edits report an error and retain the active settings. A build without
OpenColorIO refuses a requested custom configuration rather than approximating
it. The Windows dependency manifest includes OpenColorIO and OpenEXR.

## Headless rendering

```sh
formwright_render scene.andcc image.exr --format exr-multilayer-half
formwright_render scene.andcc image.png --format png16 --transparent
formwright_render scene.andcc image.png --ocio-config config.ocio \
  --input-space 'Linear Rec.709' --display sRGB --view AgX --look None
```

The `.exr` extension defaults to single-layer HALF; `.png` defaults to PNG8.
Explicit formats must match the extension. `--opaque` flattens PNG output;
`--transparent` preserves coverage (the default). `--composite GRAPH.json`
includes the compositor result. CLI color options are explicit and do not
implicitly consume viewport render settings.

## Pass capture and inspection

**Capture passes** in Output records emission, diffuse/glossy direct,
indirect and color, AO, Mist and object/material index passes without requiring
a compositor. Captured passes appear in F12's scrolling Output selector.
A loaded compositor and multilayer export also request those passes.
**Cryptomatte** separately enables object/material coverage capture; choose a
multilayer EXR format to export it with its manifests. Changing capture from
off to on restarts F12. Both choices persist in `.render.json`.

The CLI equivalents are `--passes` and `--cryptomatte`. Example:

```sh
formwright_render scene.andcc image.exr --format exr-multilayer-half \
  --cryptomatte --composite scene.compositor.json --write-outputs
```

File Outputs are explicit; ordinary rendering only writes the main destination.
See [compositor controls, nodes and limitations](COMPOSITOR.md).

## Viewport path-render preferences

Viewport Path Traced settings are remembered separately for each project in
`<project>.render.json`, alongside output/color/light-path preferences. Changes
are written when made and restored on reopening or restarting. Saving under a
new project name carries the current settings to its sidecar. Keep that sidecar
with the project when moving it.

Projects without saved viewport preferences start at **1080p**, with viewport
**denoise Off** and 10 samples. The 1080p mode preserves the viewport aspect ratio
and fits within 1920×1080 without upscaling smaller windows. Navigation temporarily
halves those dimensions, then restores them when the camera settles. Auto and
1/1 through 1/4 remain available. Final-render denoising is independent.

The `viewport` object stores `resolution` (Auto=0, divisors=1..4, 1080p=5),
`samples`, `denoiser` (Off=0, Edge-aware=1, OIDN=2), `tone_map`
(Standard=0, Filmic=1, AgX=2), `exposure`, `denoise_strength`, and `gpu`.
Missing viewport fields use the defaults; invalid values are rejected before
replacing saved preferences.

## Interactive scene uploads

Material and voxel-paint updates reuse Vulkan acceleration when packed
geometry is exactly unchanged. Both GPU backends skip unchanged cached
shading tables; snapshots above 1 MiB are uploaded again. Geometry edits
still rebuild acceleration, and scene edits still restart the film. CPU scene
capture and BVH building are unchanged. Memory costs and validation are in
the performance report.

## GPU work scheduling

Windows hardware tracing uses GL/Vulkan external semaphores where the driver
supports them, with two submission slots and GPU timestamps for frame-budget
estimates. Slot reuse, initial timing, readback and resource replacement can
still wait. Unsupported drivers use the blocking handoff. Diagnostic runs can
force it with `FORMWRIGHT_TRACE_SYNC=1`; this does not change project settings.
Implementation costs, measurements and reproduction are in
the performance report.

Regular Paint coverage scheduling now uses a conservative CPU triangle/UV index
after the first landed flush, with the original GPU path as fallback. Painting
shaders and exported channel values remain unchanged. Diagnostic stroke timing
includes the final frame and undo commit; normal unsynchronized timings measure
CPU elapsed work. See Paint profiling.
