# Paint hill-climb log

Score = sum of the weights of passing probes (see PAINT_HILLCLIMB.md). Max 25.

| Step | Capability | Result | Score | Probe |
|---|---|---|---|---|
| 1 | Armed channels visible in Properties > Tool: one row per channel with its swatch/value and an arm switch, All / None, a warning with none armed | accepted | 5 | `scripts/hc_paint/probe_armed_channels.py` |
| 2 | Layer rows show the channels each layer holds (B R M N H E S); opacity and blend only when changed | accepted | 9 | `scripts/hc_paint/probe_layer_channels.py` |
| 3 | Erase tool: removes the selected layer's paint in the armed channels; layers below show through; never marks a channel held | accepted | 13 | `scripts/hc_paint/probe_erase.py` |
| 5 | Tools honour armed channels: Blur, Smudge and Fill Bucket change only armed channels (already true; probe added; Clone shares Smudge's shader path) | accepted, no code change | 16 | `scripts/hc_paint/probe_tools_armed.py` |
| 4 | Per-layer channels: the selected layer lists the channels it holds, each with a use/leave-out switch and an influence %; GPU composite, export, undo and save (project format 41) follow | accepted | 19 | `scripts/hc_paint/probe_layer_influence.py` |
| 6 | Recent colours: the last 8 base / emissive colours painted with, newest first, under the colour row; one click reuses; kept in the project's `paint.recent_colors` extension block (format 42) | accepted | 21 | `scripts/hc_paint/probe_recent_colors.py` |
| 7 | Brush fill: a fill layer of just the armed channels at the brush's values (other channels show through); Set from Brush updates it, undoably | accepted | 23 | `scripts/hc_paint/probe_brush_fill.py` |
| 8 | Emission strength in Properties > Tool while editing Emissive: the painted object's material value, which scales painted emission in the viewport and glTF; subsurface was already a paintable channel | accepted | 24 | `scripts/hc_paint/probe_emission_strength.py` |
| 9 | Canvas size for new layers | deferred by the user: canvas size is rarely changed mid-session; Ctrl+R already picks 1K/2K/4K for the next session | 24 | -- |
| -- | Loose ends: header 'Paints B R M' badge (opens the channel list); no-channel message points at the switches; Erase on a mask removes mask touch-ups; Clone pinned to the armed channels | accepted | 24 | `scripts/hc_paint/probe_loose_ends.py` |
