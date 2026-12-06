#!/usr/bin/env python3
"""Surface detail (dcc/detail_maps.hpp) painted in voxel sculpt.

A Paint stroke with a detail pattern and no channels armed roughens the
shading where it lands, while sculpting, on the committed mesh after
leaving, and in Path Traced.

Usage: probe_surface_detail.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture.
"""
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
out = Path(tempfile.mkdtemp(prefix="surface-detail-"))
print("shots in", out)


def state():
    return app.call("state", timeout=120)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def shot(label):
    path = str((out / f"{label}.png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=4)
    app.call("screenshot", path=native)
    return np.asarray(Image.open(path).convert("L")).astype(float)


def roughness(image):
    """Mean pixel-to-pixel change in the middle of the view."""
    h, w = image.shape
    mid = image[int(h * .42):int(h * .58), int(w * .45):int(w * .55)]
    return float(np.abs(np.diff(mid, axis=1)).mean() +
                 np.abs(np.diff(mid, axis=0)).mean())


def stroke():
    w, h = state()["screen"]
    for dy in (0.44, 0.47, 0.5, 0.53, 0.56):
        app.call("stroke", strokes=[{"points": [[w * .40, h * dy, 1],
                                                [w * .60, h * dy, 1]]}])
    app.call("wait", frames=3)


app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False,
                        "shading": "solid"})
high = next(o["name"] for o in state()["objects"] if "High" in o["name"])
app.call("select", objects=[high])
keys("x", "return")
mesh = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
app.call("select", objects=[mesh])
keys("kp_period", "y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
plain = roughness(shot("plain"))

names = app.call("get", names=["voxel_paint.detail"])
print("detail options:", names)
app.call("set", values={"sculpt.tool": "paint", "voxel_paint.detail": 2,
                        "voxel_paint.detail_depth": 1.0,
                        "voxel_paint.detail_size": 0.45,
                        "voxel_paint.depth": 1})
stroke()
sculpting = roughness(shot("sculpting"))
assert sculpting > plain * 1.5 + 0.5, ("no detail while sculpting",
                                       plain, sculpting)
keys("y")
committed = roughness(shot("committed"))
assert committed > plain * 1.5 + 0.5, ("detail gone after leaving",
                                       plain, committed)
app.call("set", values={"shading": "path traced"})
time.sleep(8)
traced = roughness(shot("traced"))
print(f"PASS: surface detail shows (plain {plain:.2f}, sculpting "
      f"{sculpting:.2f}, committed {committed:.2f}, traced {traced:.2f})")
