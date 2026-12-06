#!/usr/bin/env python3
"""Step 4: the selected layer lists the channels it holds, each with a
switch (use / leave out) and an influence %, as Impasto does; export and
undo follow."""
import numpy as np

from common import app, click, control, enter_paint, export, keys, state, \
    stroke, channel_map

low = enter_paint()
click("Tool")
click("Arm Roughness")
click("Roughness")
app.call("set", values={"paint.value": 0.1})
keys("ctrl+n")
stroke()
click("Layers")
control("Base Color %")
control("Roughness %")
control("Use Roughness")
full = export(low)
rough_full = channel_map(full, "rough")
painted = np.abs(rough_full - 0.1) < 0.03
assert painted.sum() > 300, painted.sum()


def red(files):
    base = [v for k, v in files.items() if "base" in k.lower()][0][..., :3]
    return int((np.abs(base * 255 - [196, 68, 62]) <= 3).all(axis=2).sum())


# Leave roughness out: the stroke's roughness goes, its colour stays.
click("Use Roughness")
assert state()["layers"][-1]["influence"][1] == 0, state()["layers"][-1]
off = export(low)
below = channel_map(off, "rough")[painted]
assert float(np.abs(below - 0.1).mean()) > 0.1, "roughness still there"
assert red(off) > 0.9 * red(full), "base colour lost"
click("Use Roughness")

# Half influence: halfway between the layer below and the stroke.
click("Roughness %")
app.call("text", text="50")
keys("enter")
app.call("wait", frames=2)
assert abs(state()["layers"][-1]["influence"][1] - 0.5) < 1e-3
half = channel_map(export(low), "rough")[painted]
expect = (below + 0.1) / 2
assert float(np.abs(half - expect).mean()) < 0.03, \
    float(np.abs(half - expect).mean())

keys("ctrl+z")
assert abs(state()["layers"][-1]["influence"][1] - 1) < 1e-3, "undo"
print("PASS: per-layer channel switches and influence %, in export, undoable")
