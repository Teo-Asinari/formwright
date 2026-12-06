#!/usr/bin/env python3
"""Step 7: a fill layer from the brush holds only the armed channels at
their values (Impasto's per-channel fill); the rest show through; Set from
Brush updates it, undoably."""
import numpy as np

from common import app, click, enter_paint, export, keys, state, stroke, \
    channel_map

low = enter_paint()
stroke()  # some base colour below, to see that it shows through
click("Tool")
click("None")
click("Arm Roughness")
click("Roughness")
app.call("set", values={"paint.value": 0.2})
before = export(low)
click("Layers")
click("Brush Fill")
top = state()["layers"][-1]
assert top["channels"] == "R", top
filled = export(low)
rough = channel_map(filled, "rough")
covered = np.abs(rough - 0.2) < 0.02
assert covered.mean() > 0.3, ("roughness not filled", covered.mean())


def base(files):
    return [v for k, v in files.items() if "base" in k.lower()][0][..., :3]


assert np.abs(base(filled) - base(before)).max() < 0.02, "base colour changed"

click("Tool")
click("Roughness")
app.call("set", values={"paint.value": 0.7})
click("Layers")
click("Set from Brush")
again = channel_map(export(low), "rough")
assert np.abs(again[covered] - 0.7).mean() < 0.02, "Set from Brush"
keys("ctrl+z")
undone = channel_map(export(low), "rough")
assert np.abs(undone[covered] - 0.2).mean() < 0.02, "undo"
print("PASS: brush fill holds just the armed channels at the brush values; "
      "Set from Brush updates it; undo")
