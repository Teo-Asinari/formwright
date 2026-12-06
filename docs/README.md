# Documentation guide

New here? The [README](../README.md) has the download and a quick start, and
the [user guide](USER_GUIDE.md) covers every mode and tool.
[BUILDING](../BUILDING.md) covers builds, architecture and headless use.

## Using the application

- [User guide](USER_GUIDE.md): the full reference to the viewport, modes and
  tools.
- [Keyboard shortcuts](KEYBOARD_SHORTCUTS.md): generated registered actions by input context.

- [Viewport UX](VIEWPORT_UX.md): workspace controls, number fields, axis
  conventions, and dated interaction changes.
- [Painting, seams, and sculpting](painting-sculpting.md): practical workflow
  notes, current stamp controls, and topology detail settings.
- [UV editing](UV_ATLAS_NOTES.md): seams, unwrap algorithms, atlas selection,
  group transforms, clearing, and limitations.
- [Planar Cut](PLANAR_CUT.md): splitting meshes, caps, and cancellation.
- [Voxel sculpting](VOXEL_SCULPTING.md) and
  [surface sculpting](SURFACE_SCULPTING.md): tools, representation, and budgets.
- [PBR painting and baking](PBR_PAINTING.md): channels, layers, procedural
  materials, masks, the freeze, filters, anchors, baking, and exports.
- [Shading workspace](SHADING_WORKSPACE.md), [World](WORLD.md), and
  [Compositor](COMPOSITOR.md): node editors and supported behavior.
- [Render output](RENDER_OUTPUT.md): color management, passes, exports, and
  per-project viewport render preferences.
- [Outliner](OUTLINER_MODEL.md) and [Pose](POSE_TOOL_NOTES.md): focused
  controls and implementation limits.
- [glTF compatibility](GLTF_COMPATIBILITY.md): interchange guarantees and losses.

## Development and integration

- [Documentation maintenance](DOCUMENTATION_MAINTENANCE.md): install the Git
  hook, refresh generated shortcuts, and review relevant guides per commit.
- [Voxel responsiveness measurements](VOXEL_RESPONSIVENESS_2026_11.md): native
  Windows paint timings, explicit-remesh limits, preservation overhead and
  the remaining sculpt-brush bottleneck.

- [Surface voxel paint](VOXEL_SURFACE_PAINT_2026_11.md): surface-only defaults,
  explicit deep painting, native benchmark comparisons and preservation tests.
- [Brush images](BRUSH_IMAGES.md): alpha and stencil images in texture Paint
  and voxel Paint, and custom surface relief painted on voxel sculpts.
- [Voxel-first workflow](VOXEL_FIRST_WORKFLOW.md): the plan to sculpt and
  paint in voxels without UV seams, and its remaining steps.
- [Voxel-first remaining work](VOXEL_FIRST_TODO.md): what is left of the
  voxel-first plan, as a checklist.
- [UV unwrap baseline](UV_UNWRAP_BASELINE.md): Smart UV Project and xatlas
  measured on sculpts (islands, fill, stretch), and the targets for the
  automatic export unwrap.
- [Mesh decimation baseline](MESH_DECIMATE_BASELINE.md): the export's
  decimator against voxel re-extraction, measured by distance and through a
  baked normal map.
- [PBR painting](PBR_PAINTING.md): layers, masks, the freeze, smart materials, the
  25-material library, brush dynamics and presets, and baking.

- [Code style](CODE_STYLE.md), [concurrency](CONCURRENCY.md) and
  [fuzzing](FUZZING.md).
- [Project format and durability](PROJECT_FORMAT.md),
  [session format](SESSION_FORMAT.md), and [image storage](IMAGE_STORAGE.md).
- [Agent protocol](AGENT_PROTOCOL.md) and
  [agent-driven workflow](AGENT_DRIVEN_WORKFLOW.md).
- [Evaluation and rendering](EVALUATION_RENDERING.md),
  [ray-tracing parity](RAY_TRACING_PARITY.md), and
  [GPU paint backend](GPU_PAINT_BACKEND.md).

## Decisions, proposals, and history

- [C++23 core decision](ADR-0001-CPP23-CORE.md) is accepted;
  [architecture bake-off](ARCHITECTURE_BAKEOFF.md) is the earlier proposal.
- [PTEX support](PTEX_SUPPORT.md) is a proposal, not an implemented backend.
- [Sculpt inventory](SCULPT_TOOL_INVENTORY.md) contains a dated comparison and
  implementation batches; consult the current sculpt guides for controls.
- [BUI reference](BUI_REFERENCE.md) records the UI reference and known gaps.
- [Viewport structure](VIEWPORT_STRUCTURE.md) records why the viewport gets
  incremental decoupling rather than a file breakup pass (2026-11-23).
- [Competitive landscape](COMPETITIVE_LANDSCAPE.md) compares voxel sculpting
  and PBR painting with 3DCoat, Substance 3D Modeler and Blender (2026-11-23).

When behavior changes, update its focused reference and the user guide
controls or BUILDING instructions that describe it. Record validation in STATUS and task
completion in MILESTONES. Preserve dated reports as evidence of their own
checkpoint rather than treating their measurements as current guarantees.

