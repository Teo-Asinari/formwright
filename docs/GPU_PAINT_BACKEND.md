# GPU paint backend boundary

The viewport paint implementation currently owns OpenGL names and the draw
passes inside the viewport sources (`src/viewport_render.cpp`,
`src/viewport_paint.cpp`, `src/viewport_gl.cpp`). That is appropriate for the standalone
viewport, but those names must not cross into Blender: Blender's GPU context
and resource lifetime have to remain authoritative. The portable boundary
should therefore own the paint session's logical state while a host supplied
resource provider owns the actual GPU objects.

The following is the proposed API shape. It is deliberately a contract rather
than an implementation, so the standalone OpenGL viewport and a Blender
adapter can use different shader and resource wrappers.

```cpp
using PaintTextureId = std::uint64_t;       // opaque to the session
using PaintFramebufferId = std::uint64_t;  // opaque to the session

struct PaintTextureDesc {
  std::uint32_t width{}, height{};
  PaintTextureFormat format{PaintTextureFormat::rgba8};
  PaintTextureUsage usage{PaintTextureUsage::sampled_render_target};
};

struct PaintGeometry {
  std::span<const PaintVertex> vertices; // position + UV, stable for a session
  std::span<const std::uint32_t> indices;
  std::uint64_t revision{};
};

struct PaintView {
  Mat4 model{};
  Mat4 view_projection{};
  PaintTextureId scene_depth{}; // host viewport depth, never read back
  std::uint32_t viewport_width{}, viewport_height{};
};

struct PaintDab { float screen_x{}, screen_y{}, radius{}, pressure{1.F}; };
struct PaintDabBatch { std::span<const PaintDab> dabs; };

class PaintGpuResourceProvider {
public:
  virtual ~PaintGpuResourceProvider() = default;
  virtual PaintTextureId create_texture(PaintTextureDesc) = 0;
  virtual void destroy_texture(PaintTextureId) noexcept = 0;
  virtual PaintFramebufferId create_framebuffer(std::span<const PaintTextureId> color,
                                                PaintTextureId depth_stencil) = 0;
  virtual void destroy_framebuffer(PaintFramebufferId) noexcept = 0;

  // These are the only synchronization operations. The provider may implement
  // them with a mapped transfer, a staging buffer, or the host GPU API.
  virtual void readback(PaintTextureId, ImageRegion, std::span<std::uint8_t>) = 0;
  virtual void upload(PaintTextureId, ImageRegion, std::span<const std::uint8_t>) = 0;
};
```

`PaintGpuResourceProvider` is called only on the graphics thread and while the
host context is current. A provider must not return a name from another
context. The session destroys every resource it created before the provider is
destroyed, or the host can first call `abandon_context()` to make destruction
logical-only and then recreate resources from the durable CPU snapshot.

The logical session should expose the following operations:

```cpp
class GpuPaintSession {
public:
  GpuPaintSession(PaintGpuResourceProvider&, PaintGeometry,
                  std::uint32_t resolution);
  void set_view(PaintView);                       // invalidates depth cache
  void begin_stroke();
  PaintFlushResult submit(PaintDabBatch);         // GPU only, no readback
  void end_stroke();
  void undo(); void redo();                       // explicit tile transfers
  void set_layer(PaintLayerState);
  void composite(PaintCompositeRegion = {});      // GPU only
  [[nodiscard]] std::array<PaintTextureId, 7> channel_textures() const;
  [[nodiscard]] std::vector<PaintReadback> readback(PaintReadbackRequest);
  void restore(std::span<const PaintLayerSnapshot>); // explicit upload
  void abandon_context() noexcept;
};
```

The session owns the seven channel targets, per-layer targets, coverage and
composite resources, and the logical layer metadata. It does not own Blender
images, Blender mesh data, a window, or a scene/dependency-graph object. The
host keeps the geometry alive until the session is rebuilt after a geometry
revision. `channel_textures()` is consumed by the host material draw while the
same graphics context is current; it is not a promise that the IDs are valid
outside that draw.

`submit()` may run coverage, undo capture, and the MRT dab pass internally, but
must report whether a flush performed a readback for undo. A first vertical
slice can retain the current 128-pixel tile undo policy. Durable save/export
must call `readback()` explicitly, so the normal stroke path never silently
flushes a texture to CPU memory. Blender's own image undo can replace the tile
history later, once the GPU resource lifetime is proven.

The Blender slice should use one base-color layer and an adapter that maps the
selected evaluated mesh's position/UV batch and current viewport depth texture
to `PaintGeometry`/`PaintView`. Its material draw binds `channel_textures()[0]`
for the selected object. Only after this path proves same-context residency
should the adapter add the remaining six channels, layers, masks, or file
persistence.

## Implemented boundary skeleton

`include/dcc/gpu_paint_session.hpp` and `src/gpu_paint_session.cpp` now provide
the host-neutral ownership shell. `GpuPaintSession` allocates seven composite
textures, one seven-texture base layer, and host-provider framebuffers; it can
add layers, expose opaque texture IDs, validate geometry revisions and paint
regions, and forward explicit readback/upload requests. `abandon_context()`
forgets all names without calling provider destruction, while
`context_restored()` allocates a fresh set. `set_view()` invalidates the depth
cache whenever the depth texture, viewport, or matrices change.

The shell deliberately does not issue a dab draw or composite pass yet:
`submit()` records the batch size and returns without readback. The existing
standalone OpenGL viewport remains unchanged. `tests/test_gpu_paint_session.cpp`
uses a provider spy to verify allocation, destruction, explicit transfer calls,
geometry revision changes, and context abandonment/restoration. The next
implementation step is a standalone OpenGL provider/renderer that plugs the
existing dab and composite shaders into this shell; only then should a Blender
provider be attempted.

The shell now also accepts an optional `PaintGpuRenderer`. It receives the
active layer texture, geometry, view/depth texture, brush state, and dab batch
for submission, and receives all output/layer channel handles for compositing.
The callback is the intended place to connect the existing UV-space MRT dab
shader; it does not own or destroy textures and it cannot trigger a hidden
readback. A provider-only session retains the original no-render skeleton for
hosts that want to validate ownership first.

`PaintGpuCommandContext` is also available for hosts that want the session to
drive their renderer directly. It provides explicit framebuffer and texture
binding, one-time geometry upload keyed by the geometry revision, batched dab
drawing, and channel-stack compositing. The session invokes these commands
without exposing native GL names and never calls `readback()` from command
submission. The command context is still an interface: no OpenGL
implementation has been added, and the existing viewport remains unchanged.

The dab command now receives the active layer's framebuffer and a span of all
armed channel targets. This preserves the seven-channel MRT contract: a host
renderer can bind one framebuffer and write base color, scalar maps, normal,
emissive, and subsurface in one pass. The session derives that span from the
per-channel alpha flags in `PaintBrushState`; disarmed channels are omitted.
The current OpenGL resource provider supplies the opaque resource lifetime and
explicit transfer mapping, while shader dispatch remains the host command
context's responsibility.

Risks that remain explicit are Blender GPU API version churn, backend-specific
texture sharing rules, evaluated-mesh changes during a stroke, color-space
handling, and integrating tile undo with Blender's global undo stack. None of
these should be hidden behind a Python image update, since that would restore
the flush behavior this boundary is intended to remove.
