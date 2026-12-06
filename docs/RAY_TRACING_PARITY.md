# Ray-tracing parity with Cycles

Audit date: 2026-11-06. This describes implemented behavior, not a percentage
of Blender feature names. Matching our CPU, OpenGL and Vulkan implementations
is a separate validation target from matching Cycles' numerical output.
We have not run a controlled Cycles image-quality or performance benchmark.

## Current foundation

Formwright has triangle-BVH path tracing on CPU and OpenGL, plus Vulkan hardware
ray queries where supported. It includes global illumination, environment
importance sampling, multiple importance sampling, Russian roulette, area and
sized lights, metallic/roughness shading, transmission/IOR, alpha shadows,
coat, sheen, specular controls, emission, random-walk subsurface scattering,
thin-lens depth of field, denoising, render passes, Cryptomatte, OpenEXR and
OpenColorIO. Voxel paint's built-in detail patterns and custom surface relief
([brush images](BRUSH_IMAGES.md)) bend the shading normal identically in the
viewport, the CPU tracer and both GPU tracers, and its relief paint is laid
over the voxel paint the same way in all four; `tests/test_gpu_path_trace.cpp`
compares the OpenGL tracer's relief and relief paint against the CPU, channel
by channel and pixel by pixel. The Vulkan ray-query tracer shares the shader
code but has no automated comparison. These are useful capabilities, but do not establish production
parity. The BSDFs and other models are our implementations.

## Remaining gaps

| Area | Current limitation and practical effect |
| --- | --- |
| Volume transport | V1 and V2 add homogeneous material volumes from Blender's Principled Volume on CPU, OpenGL and Vulkan: absorption, Henyey-Greenstein scattering and emission inside closed meshes, attenuated shadow rays, and volume-only materials. V3 adds editing in the Material tab and Shader Editor, and `.blend` import, which the 5.1 fixture checks. World volumes, varying density and smoke/fire/VDB remain. World `cloud_volume` is still only an environment backdrop. |
| Shader evaluation | Surface node graphs bake to maps rather than evaluate closures at each hit. View-dependent nodes are missing, mixed shaders blend parameters, and several inputs become material-wide averages. UV and bake resolution restrictions remain. |
| BSDF breadth | Anisotropy, strand/hair shading, thin-walled glass and a separate coat normal remain missing. Several Principled parameters cannot vary through painted maps. Existing coat/sheen/glass behavior has not been established as numerically equivalent to Cycles. |
| Sampling and noise | C3 adds opt-in adaptive pixel sampling, a noise threshold and minimum/maximum budgets on CPU, OpenGL and Vulkan, with per-pixel pass/denoiser/Cryptomatte normalization. GPU convergence is resident on the device except when Cryptomatte is enabled, which retains periodic film readback. C4 samples emissive triangles as lights, drawn by power and then by solid angle, with MIS against BSDF hits. C5 adds Cycles' light tree over positioned lights and emitters: one light per shading point, chosen by importance, and the same chance recomputed for MIS. C7 adds per-material Emission Sampling (None, Auto, Front, Back, Both). The tree has no adaptive splitting, and path guiding is absent. Difficult indirect illumination remains an important target. |
| Light paths and visibility | C2 adds separate total/diffuse/glossy/transmission/transparent limits and camera/diffuse/glossy/transmission/shadow visibility on CPU, OpenGL and Vulkan. Light linking, shadow catcher and specialized caustic controls remain. Holdout, Indirect Only and render visibility are also supported. |
| Caustics | Ordinary paths can produce caustic effects, but specialized shadow-caustic sampling and the corresponding object/light controls are absent. This is especially relevant to noise under glass. |
| Geometry | Triangle rendering; no native curve/hair primitives or adaptive subdivision/micropolygon displacement. Height maps perturb shading normals. Sculpted geometry itself is rendered normally. |
| Camera and animation | Perspective and orthographic thin-lens cameras exist, with aperture blades, rotation and ratio, and a live focus object (C7). Panoramic, fisheye and stereo cameras, transform and deformation motion blur, and animation output remain gaps. |
| Production passes | C6 adds the shadow catcher: direct-light shadows from other objects, as black with alpha or darkening the background, on CPU, OpenGL and Vulkan. It does not yet keep indirect light, reflections or colour bleeding, and there are no separate Shadow Catcher passes. No dedicated environment/transmission/volume passes. Cryptomatte lacks an asset layer and eyedropper. General view-layer and animation workflows are limited. |
| Lighting controls | Rectangle lights are drawn over their solid angle (C7). Portals and area-light spread remain. Raster Rendered shading also has lighting approximations that should not be confused with the path tracers. |
| World shaders | Existing primitive/texture/color/vector CPU support has been added in C1. Broader Cycles World node coverage and true per-ray World evaluation remain. Lighting and secondary rays are baked to a panorama; live viewport tracing and F12 evaluate the camera-visible graph at output film resolution, avoiding panorama blur for stars. The standalone render CLI retains panorama backgrounds. The Light Path distinction is currently camera versus illumination. Legacy analytic sky/cloud effect controls still use literal CPU parameters rather than all GPU field links. |
| Device/performance parity | Vulkan acceleration does not imply parity with Cycles' device backends, memory behavior or scene-update efficiency. We have not measured comparable scenes against Cycles. |

For the surface-graph limitations, see
[Shading workspace](SHADING_WORKSPACE.md). Code boundaries are
[`TraceSettings`](../include/dcc/path_trace.hpp),
[the integrator](../src/path_trace.cpp),
[surface shading](../src/path_trace_shading.cpp), and
[World evaluation](../src/world_graph.cpp).

The Cycles side of this comparison is supported by its
[official feature overview](https://www.blender.org/features/rendering/),
[feature catalog](https://www.cycles-renderer.org/features/),
[sampling documentation](https://docs.blender.org/manual/en/4.2/render/cycles/render_settings/sampling.html),
and [renderer settings source](https://github.com/blender/blender/blob/main/intern/cycles/blender/addon/properties.py).
Device-specific restrictions in Cycles should be checked for a particular
Blender version and device; the table does not imply every Cycles feature is
available on every backend.

## Implementation order

C1 fixes a visible correctness gap first: World nodes that previously returned
black on CPU now evaluate their math, textures, colors, vectors and secondary
outputs, with direct CPU/GLSL comparisons. The CLI now consumes project World
graphs and can produce separate camera/background panoramas.

C2 adds explicit light-path controls and inherited object ray visibility,
including project persistence, undo, render preferences and CLI flags. Zero
scattering bounces retain direct lighting and camera emission; invisible
geometry is rejected during traversal and consumes no transparency budget.
[Controls and counting rules](RENDER_OUTPUT.md#light-path-controls).

C3 adds opt-in adaptive sampling and preserves unequal sample counts through
display, denoising and output. Its convergence heuristic and GPU memory/readback
tradeoffs are documented in [Adaptive sampling](RENDER_OUTPUT.md#adaptive-sampling).

C4 makes emissive surfaces lights: one emissive triangle drawn by power, a
point on it drawn by solid angle, and MIS against the BSDF rays that meet it.
It also corrects MIS under per-type bounce budgets. A light sample is now
weighted only against the BSDF samples that can continue, so a spent diffuse
budget no longer darkens the direct light of sized lights.
[Emission sampling](RENDER_OUTPUT.md#emission-sampling).

C5 adds the light tree. Positioned lights and emitters share one BVH bounded
by position, orientation cone and power, and each shading point descends it
to one light. On CPU, OpenGL and Vulkan, a scene of 24 lights and 80
emissive tiles gives the same image as sampling every light. Among 300
emissive tiles, noise is about a third of the by-power choice's.
[Light tree](RENDER_OUTPUT.md#light-tree).

V1 to V3 add homogeneous material volumes and their editing; C6 adds the
shadow catcher ([Shadow catcher](RENDER_OUTPUT.md#shadow-catcher)).

Next useful milestones are per-hit surface shader evaluation, world volumes
and varying density, and a measured comparison against Cycles. Surface closure
execution and geometry/displacement are larger architectural projects.
Motion blur and sequence rendering depend on an animation model and remain
outside the current still-image milestones. The roadmap retains these gaps;
C1 to C7 do not mark full World or Cycles parity complete.
