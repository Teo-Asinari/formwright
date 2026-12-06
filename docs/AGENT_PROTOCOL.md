# Agent command protocol v1

`formwright_cli --protocol` reads one JSON request per line; `--request JSON` is the
equivalent command-line form. Every request must contain `"version":1` and a
string `method`. Responses are one JSON object per request. The legacy
`--command` canonical codec remains supported.

Methods are `capabilities`, `apply` (with a canonical `transaction` string),
`scene.get`, `undo`, and `redo`. `capabilities` is the negotiation entry point.
`scene.get` returns stable IDs and typed arrays for meshes, materials, images,
and objects. Failures return `ok:false` and an error object with a stable
category (`protocol`, `decode`, `validation`, or `journal`), a message, and,
when applicable, `command_index`.

Example:

```sh
formwright_cli --request '{"version":1,"method":"capabilities"}'
```

Unknown versions fail instead of being interpreted as v1. Version 1 JSON is a
deliberately narrow envelope: transaction payloads continue to use the
canonical codec, ensuring journals and older clients share one command model.

Selected objects in viewport `state` include `world_geometry` corner counts,
centroid and bounds, computed from the live sculpt when it is active. These
statistics support placement checks across sculpt commit and undo/redo.
`uv.unwrapping` reports whether a background unwrap is pending. `sculpt`
state reports `relief_cells` and `relief_hash` (a sum of per-patch hashes,
independent of storage order) for the open voxel session's custom surface
relief, and `scene_reliefs` for the scene's relief layers;
`voxel_paint.relief_erase` switches the relief brush to erase
(`scripts/verify_voxel_relief.py`). Texture brush properties include
`paint.brush_preset` (a preset's slug), `paint.save_brush`, and the dynamics
`paint.pressure_opacity`, `paint.pressure_size`, `paint.min_size`,
`paint.pressure_gamma`, `paint.scatter`, `paint.cluster`,
`paint.size_jitter`, `paint.opacity_jitter`, `paint.angle_jitter`,
`paint.random_turn` and `paint.hue_jitter`, `paint.saturation_jitter`,
`paint.value_jitter` (`scripts/verify_brush_dynamics.py`). Voxel Paint
patterns use `voxel_paint.pattern` (a library material's slug, or `none`),
`voxel_paint.pattern_size`, `voxel_paint.pattern_height` (lay the
pattern's height as relief) and `voxel_paint.pattern_relief`. Export for Engine and
Game-Ready Copy take `game_copy.triangles` (`5k`, `20k`, `50k`, `100k`) and
`game_copy.texture` (`1K`, `2K`, `4K`, or a texel density: `256/m`,
`512/m`, `1024/m`). The colour picker opens with
`paint.picker_open`; `paint.color_hue` (degrees),
`paint.color_saturation` and `paint.color_value` (percent) set the selected
colour channel as its H, S and V rows do. Workspace state
includes `outliner_width`, `shelf_width` and resize-grip controls with their
rectangles; send pointer drags to exercise the normal divider input path.
