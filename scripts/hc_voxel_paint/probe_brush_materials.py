#!/usr/bin/env python3
"""Brush materials: picking one sets and arms the paint channels, and voxel
paint with it shows its colour and glow.

Saving is left to the unit test: it writes the user's own settings file.

Usage: probe_brush_materials.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture.
"""
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
out = Path(tempfile.mkdtemp(prefix="brush-materials-"))


def state():
    return app.call("state", timeout=120)


def get(name):
    return app.call("get", names=[name])[name]


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def shot(label):
    path = str((out / f"{label}.png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=4)
    app.call("screenshot", path=native)
    return np.asarray(Image.open(path).convert("RGB")).astype(float)


app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False})
mesh = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
app.call("select", objects=[mesh])
keys("kp_period", "y", "/")
assert state()["mode"] == "sculpt_voxel", state()["mode"]

# Gold: metallic, glossy, and every surface channel armed.
app.call("set", values={"paint.material": "Gold"})
assert abs(float(get("voxel_paint.metallic")) - 1) < 1e-4
assert abs(float(get("voxel_paint.roughness")) - 0.25) < 1e-3
armed = {c["name"] for c in state()["paint_channels"] if c["armed"]}
for name in ("Base Color", "Roughness", "Metallic", "Emissive",
             "Emission Strength", "Subsurface"):
    assert name in armed, (name, armed)
assert "Gold" in state()["messages"][-1], state()["messages"][-1]

# Lava painted on: glowing orange in Material view.
app.call("set", values={"paint.material": "Lava", "sculpt.tool": "paint",
                        "voxel_paint.depth": 1, "voxel_brush.strength": 1.0,
                        "shading": "material"})
before = shot("before")
w, h = state()["screen"]
for _ in range(2):
    app.call("stroke", strokes=[{"points": [[w * .45, h * .47, 1],
                                            [w * .55, h * .47, 1],
                                            [w * .55, h * .53, 1],
                                            [w * .45, h * .53, 1]]}])
after = shot("after")
mid = (slice(int(h * .44), int(h * .56)), slice(int(w * .44), int(w * .56)))
a = after[mid]
orange = ((a[..., 0] > 180) & (a[..., 0] > a[..., 1] + 40) &
          (a[..., 1] > a[..., 2] + 20)).mean()
print("orange share", round(float(orange), 3), "shots in", out)
assert orange > 0.1, ("lava did not glow orange", orange)
print("PASS: a brush material sets and arms the channels; painting with "
      "Lava glows orange")
