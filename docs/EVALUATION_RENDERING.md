# Evaluation and rendering contract

The evaluation graph is the revision boundary between transactional edits and
render work.

## Snapshot contract

`dcc::EvaluationGraph::publish` copies the current transactional `Scene` into
an immutable `SceneSnapshot`. A snapshot has a monotonically increasing
revision, a deterministic content hash, and an optional `render_hash` for
display-side dependencies. Publishing identical canonical state and render
hash reuses the revision. `snapshot()`, `stamp()`, `valid()`, and
`invalidated_since()` are thread-safe.

The viewport publishes its `SceneBridge` history into this graph whenever the
transactional scene is attached or synchronized. The graph contains identity,
transform, and dependency state. It deliberately does **not** duplicate the
large display-side `PreviewScene` geometry; preview vertices and indices remain
owned by the viewport/GPU buffers. `preview_scene_hash()` covers those buffers
and their draw bindings, textures, lights, cameras, visibility, seams, and
ambient render settings; the viewport supplies that hash as the render
dependency boundary.

## Job contract

`schedule` is the stable-snapshot API. A job evaluates exactly the snapshot it
captured, even if a newer revision is published later. Use it for work whose
result is independently versioned or deliberately historical.

`schedule_latest` is the render-cache API. It invokes its callback only when
the captured snapshot is still current, under the graph's revision gate. A
newer publication wins before an old callback can replace a current result.
The callback must be short and must not call back into graph publication or
query methods while the gate is held; it should commit an already-computed,
revision-tagged cache result.

Cancellation remains cooperative: a callback that has started may finish, but
cancelled jobs skip callbacks that have not started.

## Render paths

The headless path consumes `SceneSnapshot` directly and produces deterministic
RGBA8 pixels, revision/content/image hashes, coverage, object count, and
triangle count. The CLI exposes those results through `render.get`; callers
that need the actual bytes may set `include_pixels: true` to receive the
row-major RGBA8 payload as `rgba_hex`, while the default response stays small.

The interactive viewport consumes the same revision boundary for transactional
identity and transforms while retaining display geometry outside the
transactional scene. Its immutable render cache now supplies object models,
visibility, lights, ambient settings, draw/material bindings, channel
selections, and the active camera/render settings. GPU geometry and texture
storage remain owned by their existing buffers, while immutable channel
bindings select those resources. Preview texture replacement now rebuilds the
GPU texture set and channel bindings when the texture dependency revision
changes.

## Path tracer

`dcc/path_trace.hpp` is an offline CPU path tracer over the display snapshot.
`build_trace_scene` copies the `PreviewScene`, per-object matrices,
visibility, map overrides (a live paint session's targets, the subsurface
channel) and a probe-frame environment into an immutable `TraceScene`, so a
render can run on a worker while the viewport keeps editing.

- Geometry: world-space triangles in a binned-SAH BVH. Unowned draws and
  objects hidden for render (or flagged hidden, e.g. journal-deleted) are
  skipped, matching the viewport.
- Materials: Blender's Principled BSDF in the parts Formwright has
  (`dcc::BsdfInputs`). Lambert + GGX with height-correlated Smith and Schlick
  Fresnel, the same terms as Rendered shading, with the same map encodings
  (base colour and emissive decoded with gamma 2.2), F0 from the IOR,
  specular level and tint. Transmission is pbrt-v4's rough dielectric (exact
  Fresnel, total internal reflection, 1 / eta^2 radiance scaling), tinted by
  the base colour on the way in, choosing reflection or refraction by what
  each brings back; vertex normals say which side of a glass object a ray is
  on. A coat (GGX at IOR 1.5) sits over everything and takes its Fresnel off
  the layers below; sheen is the Charlie distribution with Neubelt's
  visibility. Alpha clips at a cutoff or blends stochastically, for camera
  rays and shadow rays alike, walking hit by hit only in a scene that has
  an alpha material. Emission is its colour (or an emissive map) times its
  strength. Normal maps use a UV-derived tangent frame; painted height is a
  texel-space bump. Rendered shading approximates the same inputs: hashed
  alpha, the environment refracted through glass (objects behind it are not),
  and the coat and sheen lobes for lights and environment.
- Lights: scene lights with Rendered shading's intensity convention, and the
  environment (plus ambient) importance sampled from a piecewise-constant
  equirect distribution, combined with BSDF sampling by the power heuristic.
  A light with a size -- a point or spot light's sphere, a sun's disc, an
  area light's panel -- emits its power as Blender's does; it is sampled by
  the cone it fills (a panel by its area) and found by BSDF rays too, the
  two weighted by the power heuristic. Lights occlude nothing.
- Subsurface: a random walk with hero-channel distance sampling, a global
  per-channel mean free path, and Van de Hulst albedo inversion.
- Determinism: every pixel sample is seeded from its pixel and sample index,
  so a film is identical under any thread schedule. A cancelled pass leaves
  the film untouched.

Display (`TraceDisplay`) is applied at resolve time: exposure in stops, then
a tone map (Standard gamma 2.2 and clip, an ACES filmic fit, or minimal AgX),
then compositing over the background in display space. The optional
denoiser demodulates the film by first-hit albedo and runs five a-trous
iterations whose weights combine normal agreement, relative depth, and a
luminance tolerance scaled by the pixel's variance. Variance comes from the
film's squared-luminance sums, blended with a 5x5 spatial estimate below 16
samples. A noise-free film passes through unchanged.

`TraceDenoiser::oidn` hands the averaged colour, albedo and normal to
OpenImageDenoise's RT filter (HDR), opened at run time through its C API; see
`src/path_trace_oidn.cpp`. When the library cannot be opened, or reports an
error, resolution falls back to the edge-aware filter.

The GPU tracer (`src/gpu_path_trace.cpp`, shader in
`src/gpu_path_trace_shader.inc`) is the same integrator in GLSL 3.30. The
scene is flattened by `trace::pack_gpu_scene` into 32-bit word tables served
as buffer textures; each pass writes radiance/coverage, albedo/distance and
normal/luminance-squared to three RGBA32F targets with additive blending, and
readback yields a `TraceFilm`. `render.gpu_path_trace` (skipped without a GL
3.3 context) checks it against the closed-form light values, emission, film
row order, and the CPU tracer's converged mean (0.7275 vs 0.7278).

`render.path_trace` checks the closed-form directional and point light
values, shadowing, emission, a grey furnace, a smooth metal mirror, the
environment sampler's density, subsurface transmission through a back-lit
slab, visibility and matrices, winding-independent normals, determinism,
cancellation, input validation, tone-map range and monotonicity, exposure
in stops, and that denoising a 2-sample image cuts its error against a
512-sample reference (0.47 to 0.11 RMS) while leaving a clean image alone.

## Required future evidence

The remaining rendering milestone is complete only when the resource
replacement path is exercised by an interactive regression and the headless
and interactive paths share the documented inputs. Current tests cover
invalidation, cooperative cancellation, stale-result rejection, deterministic
hashes, representative output, performance, and memory ownership.
