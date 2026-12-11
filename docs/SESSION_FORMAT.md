# Session recordings

F10 starts and stops recording. Sessions are opt-in: nothing is recorded
until F10 is pressed, and a red **REC** badge stays on screen while it runs.

A recording goes in a folder beside the project, `<project>.formwright-rec/`:

- `session-<date>_<time>.jsonl.zst` — one session, zstd-compressed JSON
  lines. While recording it is the plain `.jsonl`, flushed after every
  event, so a crash loses at most the stroke in progress; stopping (F10, or
  closing formwright) compresses it.
- `snapshot-<hash>.andcc` — the project as it stood when a session began.
  Sessions that begin from the same state share one snapshot.

Every state a session passes through can be rebuilt by opening its snapshot
and replaying its events in order, so a session stores what was done, not
what it produced. That keeps a session to kilobytes or megabytes; the
snapshot is the large part.

`scripts/render_session.py` renders a session as a video: a headless
Formwright replays it while capturing at a fixed frame rate, with the
camera's recorded moves smoothed to one pose a frame, so the video is
smooth however slowly the frames drew.
`--clean` records the model alone, without the interface or the brush's
overlays; `--start` skips what the session did before that many seconds;
`--finale` ends on that many seconds of the finished model, path traced.

Read a session from Python with the `zstandard` package:

```python
import json, zstandard
with open(path, "rb") as f:
    text = zstandard.ZstdDecompressor().decompress(f.read()).decode()
events = [json.loads(line) for line in text.splitlines()]
```

## Replay

**Shift+F10** replays a session, chosen in a file dialog that opens on the
project's recordings (or named by the `FORMWRIGHT_REPLAY` environment variable,
for scripted runs); **Ctrl+Shift+F10** replays it eight times faster; **Esc**
stops. A badge shows the stroke being replayed.

Each stroke's samples are fed back as ordinary mouse events at their
recorded times, each preceded by its pen pressure and tilt, so the stroke
runs the same code a hand's did: picking, spacing, pressure, undo (one undo
record a stroke, as recorded). Before a stroke its camera and brush are put
back, and Ctrl's inversion is supplied as recorded; the sculptor's own view
and brush return when the replay ends. The real mouse and keys, other than
Esc, are ignored while it runs. Pauses between strokes are kept, capped at
two seconds.

Replay does not switch modes: open the snapshot (or the same scene), enter
the mode the strokes were made in on the same object, then replay. Strokes
from another mode or object are skipped and counted. A window of a
different size maps samples proportionally; one of a different shape
changes the projection, so strokes land less exactly.

## Events

Every event has `type` and `t`, seconds since the session began (the
`session` header has no `t`). Positions are logical pixels, from the top left
of the window; `view` is the window's logical size, so a sample can be
mapped onto another window size.

| type | fields |
| --- | --- |
| `session` | `schema` (1), `app`, `started`, `project`, `snapshot`, `ui_scale`, `view` [w, h] |
| `stroke` | `t`, `duration`, `kind` (`sculpt` / `paint`), `mode`, `object`, `brush`, `camera`, `samples` |
| `camera` | `camera`, when the view changed between strokes (at most ten a second) |
| `mode` | `mode`: `object`, `uv`, `paint`, `sculpt_voxel`, `sculpt_surface` |
| `select` | `objects`: the selected outliner indices |
| `action` | `action`: `undo`, `redo`, `save` |
| `end` | the session closed |

A stroke's `samples` are `[t, x, y, pressure, tilt_x, tilt_y]`, `t` in
seconds from the stroke's first sample; pressure is 1 and tilt 0 for a mouse.
The first sample is the press and the last the release.

`camera` is the orbit: `target` [x, y, z], `yaw`, `pitch` (radians),
`distance`, `ortho`, `view_half` (half the vertical field of view, radians),
and `view` [w, h].

`brush` is everything that shapes the stroke, enums as integers:

- surface sculpt: `mode` (dcc::SurfaceBrushMode), `radius`, `strength`,
  `spacing`, `falloff`, `invert`, `symmetry_x/y/z`, `auto_mask_topology`,
  `pressure_gamma`, `pressure_size`;
- voxel sculpt: `mode` (dcc::SculptBrushMode), `radius`, `strength`,
  `spacing`, `falloff`, `invert`, `symmetry_x`, `tool` (0 brush, 1 stamp,
  2 tube, 3 paint, 4 grab), `stroke_mode`, `voxel_size`; and what the
  stroke paints, so picking a material between strokes replays: `armed`
  and `channel_values` as for paint, `material` (the brush material's
  name, for readers), `pattern` (the library material or texture set's
  file name, "" for none), `pattern_size`, `pattern_relief`,
  `pattern_height`, `detail`, `detail_depth`, `detail_size`, `paint_clay`,
  `paint_surface`, `paint_depth`, `relief_erase`, `tube_subtract`,
  `tube_taper`. Sessions recorded before these were kept lack them, and
  replay paints those strokes with the current material;
- paint: `radius` (pixels), `hardness`, `opacity`, `spacing`, `channel`,
  `armed` (per channel), `channel_values` (h, s, v, scalar per channel),
  `layer`.

Where a stroke landed on the model -- 3D point, normal, UV -- is not stored:
it follows from the snapshot, the camera and the samples, and the dataset
exporter recomputes it by replaying.
