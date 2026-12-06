#!/usr/bin/env python3
"""Volumetric paint bakes onto a low-poly (docs/VOXEL_PAINT_HILLCLIMB.md,
step 6).

Paint the high-poly red in voxel sculpt, leave sculpt, then bake Base Color
from it onto the low-poly: the baked map is red where the paint was and the
high-poly's own material elsewhere.

Usage: probe_voxel_bake.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture.
"""
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import bake_flow  # noqa: E402
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
fixture_dir, asset = Path(sys.argv[2]), sys.argv[3]
shutil.rmtree(fixture_dir / f"{asset}_bake", ignore_errors=True)


def state():
    return app.call("state", timeout=120)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


names = [o["name"] for o in state()["objects"] if o["draws"] > 0]
low = next(n for n in names if "Low" in n)
high = next(n for n in names if "High" in n)
app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False})

# Paint the high-poly in voxel sculpt.
app.call("select", objects=[high])
keys("kp_period", "y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
app.call("set", values={"sculpt.tool": "paint", "paint.color": [0.9, 0.1, 0.1],
                        "voxel_paint.depth": 2, "voxel_brush.strength": 1.0})
w, h = state()["screen"]
for _ in range(2):
    app.call("stroke", strokes=[{"points": [[w * .42, h * .45, 1],
                                            [w * .58, h * .45, 1],
                                            [w * .58, h * .55, 1],
                                            [w * .42, h * .55, 1]]}])
app.call("wait", frames=3)
assert state()["sculpt"]["paint_samples"] > 1000, state()["sculpt"]
keys("y")  # leave: commits, keeps the paint
assert state()["mode"] != "sculpt_voxel", state()["mode"]

# Bake Base Color from it onto the low-poly.
app.call("set", values={"panel.properties": True})
app.call("select", objects=[low])
s = bake_flow.open_tab(app)
assert s["bake"]["source"] == high, s["bake"]
bake_flow.click(app, "Base Color")
bake_flow.click(app, "Normal")  # just the colour
assert state()["bake"]["maps"] == ["base_color"], state()["bake"]["maps"]
bake_flow.click(app, "Bake Base Color")
done = bake_flow.wait_done(app)
print("report:", done["report"])
png = fixture_dir / f"{asset}_bake" / f"{low}_base_color.png"
assert png.exists(), png
image = np.asarray(Image.open(png).convert("RGB")).astype(int)
r, g, b = image[..., 0], image[..., 1], image[..., 2]
red = int(((r > 150) & (g < 80) & (b < 80)).sum())
other = int(((r > 60) & (g > 60) & (b > 60)).sum())
print("red texels", red, "unpainted texels", other)
assert red > 500, ("the paint did not bake", red)
assert other > red, ("everything baked red", red, other)
print("PASS: voxel paint bakes onto the low-poly's base colour, the "
      "unpainted rest keeps the material's")
