#!/usr/bin/env python3
"""Verify the voxel-size view on an isolated default-cube viewport session.

Usage: verify_voxel_size_view.py AGENT_DIR [SCREENSHOT_PREFIX]
Requires Pillow. Creates disposable sculpt state; never use a working session.
"""
import math
import sys
from pathlib import Path

from PIL import Image, ImageChops

from formwright_agent import Formwright

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})
prefix = sys.argv[2] if len(sys.argv) > 2 else "/tmp/formwright-voxel-size"


def state():
    return app.call("state")


def keys(*chords):
    app.call("keys", keys=list(chords))


def click(label):
    snapshot = state()
    control = next(c for c in snapshot["workspace"]["controls"]
                   if c["label"] == label)
    x, y, w, h = control["rect"]
    scale = snapshot["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                          (y + h / 2) * scale],
                                 "button": "left"}])


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)
    return Image.open(path).convert("RGB")


app.call("set", values={"shading": "solid", "panel.world_editor": False,
                        "panel.properties": True, "panel.tools": True,
                        "sculpt.voxel_size_overlay": False})
if state()["mode"] != "object":
    keys("tab")
app.call("select", objects=["Cube"])
keys("y", "d")
app.call("set", values={"panel.tools": True})
before = state()
assert before["mode"] == "sculpt_voxel"
voxel = before["sculpt"]["active_voxel_size"]
assert voxel > 0 and not before["sculpt"]["voxel_size_overlay"]
off = shot("off")
click("Show Voxel Size")
assert state()["sculpt"]["voxel_size_overlay"]
on = shot("on")
# Ignore the shelf/button and frame timing: the viewport itself must change.
w, h = on.size
box = (int(w * .5), int(h * .15), int(w * .75), int(h * .8))
delta = ImageChops.difference(off.crop(box), on.crop(box))
assert sum(max(p) > 12 for p in delta.getdata()) > 50
assert math.isclose(state()["sculpt"]["active_voxel_size"], voxel)
keys("ctrl+shift+r")
assert not state()["sculpt"]["voxel_size_overlay"]
click("View")
click("Show voxel size")
assert state()["sculpt"]["voxel_size_overlay"]
keys("=")
finer = state()
assert finer["sculpt"]["voxel_size_overlay"]
assert math.isclose(finer["sculpt"]["active_voxel_size"], voxel)
assert 0 < finer["sculpt"]["remesh_voxel_size"] < voxel
keys("ctrl+r")
if any(c["label"] == "Confirm Voxel Remesh" for c in
       state()["workspace"]["controls"]):
    keys("ctrl+r")
finer = state()
assert 0 < finer["sculpt"]["active_voxel_size"] < voxel
assert math.isclose(finer["sculpt"]["active_voxel_size"],
                    finer["sculpt"]["remesh_voxel_size"], rel_tol=1e-4)
shot("finer")
keys("d")
assert state()["mode"] == "sculpt_surface"
assert not state()["sculpt"]["voxel_size_overlay"]
print("PASS: voxel-size Tool panel, View menu, shortcut, rendered guide, "
      "actual cell size, density changes, and mode gating")
