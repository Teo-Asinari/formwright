#!/usr/bin/env python3
"""Step 3: an Erase tool on the shelf removes the selected layer's paint in
the armed channels only, so the layer below shows through; undo restores."""
import numpy as np

from common import app, click, enter_paint, export, keys, state, stroke, \
    channel_map

low = enter_paint()
click("Tool")
click("Arm Roughness")
click("Roughness")
app.call("set", values={"paint.value": 0.1})
click("Base Color")
keys("ctrl+n")
stroke()


def red_count(files):
    base = [v for k, v in files.items() if "base" in k.lower()][0][..., :3]
    return int((np.abs(base * 255 - [196, 68, 62]) <= 3).all(axis=2).sum())


def rough_count(files):
    return int((np.abs(channel_map(files, "rough") - 0.1) < 0.03).sum())


painted = export(low)
assert red_count(painted) > 300 and rough_count(painted) > 300

# Erase with only Roughness armed: roughness goes, base colour stays.
click("Erase")
assert state()["messages"][-1] == "Tool: erase", state()["messages"][-1]
click("None")
click("Arm Roughness")
stroke()
half = export(low)
assert red_count(half) > 0.9 * red_count(painted), "erase touched base colour"
assert rough_count(half) < 0.1 * rough_count(painted), \
    ("roughness not erased", rough_count(half), rough_count(painted))
assert state()["layers"][-1]["channels"] == "BR", state()["layers"][-1]

# Erase base colour too.
click("Arm Base Color")
stroke()
gone = export(low)
assert red_count(gone) < 0.1 * red_count(painted), "base colour not erased"

# Undo brings the colour back.
keys("ctrl+z")
back = export(low)
assert red_count(back) > 0.9 * red_count(painted), "undo did not restore"
print("PASS: Erase removes the armed channels only, layer below shows; undo "
      "restores")
