# Paint hill-climb: PBR painting to Impasto parity, in Formwright' own look

A loop that improves PBR painting one small, verified step at a time. Each step
must raise a score and break nothing, or it is reverted. The reference for the
*flow* is the Impasto Blender add-on (`blender-workflow-lab/addons/impasto`):
the layer list shows what each layer holds, and the armed paint channels are
always visible and can be switched in one click. The reference for the *look*
is the design language of 524b87c/459a8cf: sentence case, line icons, one row
pitch, nothing clipped.

## Fitness

Score = sum of the weights of capability probes that pass (below). A step is
**accepted** only if:

1. its target probe goes from fail to pass;
2. every probe that passed before still passes;
3. Windows unit tests pass (91+) and the guard scripts pass:
   `verify_layers_tab`, `verify_bake_tab`, `verify_retopo`,
   `verify_workflow_asset`;
4. a screenshot of the changed UI passes the UI lint: sentence case, Blender-
   style line icons, labels on the shared left edge, 31 px rows, no clipped
   label (`..`) and no overlap.

Otherwise the step is reverted (`git restore`), retried once with a different
approach, and then marked *blocked* with a note, and the loop moves on.

Each probe is an agent script, `scripts/hc_paint/probe_<name>.py`. It runs in an
isolated hidden session on the generated fixtures, drives the UI by clicking
controls (not by internal commands), and checks app state plus pixel readback
where paint is involved. A probe is written *before* its feature, and it must
fail first.

## Capability ladder (highest value first)

| # | Capability | Weight | Impasto reference | Probe checks |
|---|---|---|---|---|
| 1 | **Armed channels visible in Properties**: a Paint channels block in the Tool tab. Every channel on one row with its swatch/value and an arm switch, plus All / None, and a warning when none is armed. The header shows armed badges. | 5 | `draw_brush_channels` | Arm Roughness + Metallic by click; a stroke writes all three channels; None shows the warning and the stroke writes nothing |
| 2 | **Layer rows show what they hold**: channel badges (B R M N H E O S) on each row | 4 | `layer_channel_summary` | Paint roughness on a new layer; its row lists R; Base stays B |
| 3 | **Erase tool**: removes the layer's paint in the armed channels | 4 | brush mode Erase | Paint, then erase: texels return to the layer below; undo restores |
| 4 | **Per-layer channels**: the selected layer lists its channels with on/off and influence % | 3 | `_draw_bindings` | Turn a layer's roughness off: the composite loses it; influence 50 halves it |
| 5 | **Tools honour armed channels**: Blur, Smudge, Clone and Fill change only armed channels | 3 | per-mode channel sets | Smudge with only Roughness armed leaves base colour unchanged |
| 6 | **Recent colours**: the last 8 base and emissive colours, one click to reuse | 2 | `draw_recent_colors` | Paint two colours; both appear; a click restores the first |
| 7 | **Fill layers per channel**: a fill layer sets a value per channel, each switchable | 2 | Fill bindings | A new fill sets roughness 0.2 only; the base colour shows through |
| 8 | **Emission strength and subsurface amount** as paintable values with sensible ranges | 1 | Emission/Subsurface groups | Emission strength 4 shows in the export |
| 9 | **Canvas resolution** for new layers (1K/2K/4K) | 1 | `default_canvas_size` | A new layer at 4K exports at 4096 px |

The ladder is re-ranked after each accepted step if a probe shows that a later
item is cheaper or already partly done.

## One iteration

1. Pick the highest-weight failing capability that isn't blocked.
2. Write its probe; run it and confirm it fails.
3. Implement the smallest change that could pass it.
4. Build and test (throttled, see below); run the probe, the earlier probes and
   the guard scripts; take the screenshot and lint it.
5. Accept: commit locally with the probe and an entry in `PAINT_HILLCLIMB_LOG`.
   Reject: revert.
6. Every few accepted steps, install to Experimental. Pushing still waits for
   the user's go-ahead.

## Compute budget (the laptop stays usable)

- Builds and tests run at **BelowNormal priority** (cl, ninja and ctest
  inherit it) with `-Jobs 4 -SkipPerf`, which leaves about half the 16 threads
  idle and gives way to anything at normal priority, such as a browser playing
  video.
- Only one build or one hidden agent session at a time; each session is quit
  after its probe.
- No perf benches and no 8K canvases in probes; fixtures stay small (2K).
