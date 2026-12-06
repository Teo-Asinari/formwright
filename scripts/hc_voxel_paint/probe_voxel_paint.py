#!/usr/bin/env python3
"""Volumetric voxel paint (docs/VOXEL_PAINT_HILLCLIMB.md, steps 1-3).

The voxel Paint tool soaks colour into the clay. It shows on the sculpt,
one stroke is one undo step, carving into the painted part still shows the
colour, and clay added with "Clay carries this material" is that colour.

Usage: probe_voxel_paint.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture.
"""
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

app = Formwright(sys.argv[1])
out = Path(tempfile.mkdtemp(prefix="voxel-paint-"))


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
    return np.asarray(Image.open(path).convert("RGB")).astype(float)


def redness(image):
    """Share of the middle of the view that reads clearly red."""
    h, w, _ = image.shape
    mid = image[int(h * .4):int(h * .6), int(w * .4):int(w * .6)]
    r, g, b = mid[..., 0], mid[..., 1], mid[..., 2]
    return float(((r > g + 40) & (r > b + 40)).mean())


def stroke(times=1):
    w, h = state()["screen"]
    for _ in range(times):
        app.call("stroke", strokes=[{"points": [[w * .46, h * .5, 1],
                                                [w * .54, h * .5, 1],
                                                [w * .54, h * .53, 1],
                                                [w * .46, h * .53, 1]]}])
    app.call("wait", frames=3)


app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False,
                        "shading": "solid"})
# The fixture's high-poly twin encloses the low-poly mesh: isolate the
# sculpt (/), or a carve shows the twin's surface rather than the sculpt's.
mesh = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
app.call("select", objects=[mesh])
keys("kp_period", "y", "/")
assert state()["mode"] == "sculpt_voxel", state()["mode"]

plain = redness(shot("plain"))
assert plain < 0.02, plain

app.call("set", values={"sculpt.tool": "paint", "paint.color": [0.9, 0.1, 0.1],
                        "voxel_paint.surface_only": False,
                        "voxel_paint.depth": 3})
depth = app.call("get", names=["voxel_paint.depth"])["voxel_paint.depth"]
assert abs(float(depth) - 3) < 1e-4, depth
stroke()
painted = redness(shot("painted"))
assert painted > 0.15, ("paint did not show", painted)

keys("ctrl+z")
undone = redness(shot("undone"))
assert undone < 0.02, ("undo left paint", undone)
keys("ctrl+shift+z")
assert redness(shot("redone")) > 0.15, "redo lost the paint"

# Carve into the painted patch: what is revealed is still red.
app.call("set", values={"sculpt.tool": "brush",
                        "voxel_brush.mode": "subtract",
                        "voxel_brush.strength": 0.08})
before_carve = state()["sculpt"]
stroke(1)
carved = redness(shot("carved"))
assert carved > 0.15, ("carving did not reveal the paint", carved)
print("PASS: voxel paint shows, undoes as one step, and carving reveals it")

# Clay that carries a material: a fresh patch of blue clay on the far side.
keys("ctrl+z", "ctrl+z")  # the carve and the paint
assert redness(shot("clean")) < 0.02
app.call("set", values={"paint.color": [0.9, 0.1, 0.1],
                        "voxel_paint.clay": True,
                        "voxel_brush.mode": "draw"})
stroke(2)
assert redness(shot("clay")) > 0.15, "added clay did not carry the colour"
# The Material section shows for every voxel tool, not only Paint.
app.call("set", values={"panel.properties": True})
tool_tab = next(c for c in state()["workspace"]["controls"]
                if c["label"] == "Tool")
x, y, cw, ch = tool_tab["rect"]
scale = state()["ui_scale"]
app.call("mouse", actions=[{"click": [(x + cw / 2) * scale,
                                      (y + ch / 2) * scale]}])
app.call("wait", frames=2)
labels = {c["label"] for c in state()["workspace"]["controls"]}
for want in ("Sculpt with this material", "Roughness", "Metallic"):
    assert any(label.startswith(want) for label in labels), (want, labels)
print("PASS: clay added with a material carries it")

# Persistence: the voxel volume and its paint are what the object keeps.
painted = state()["sculpt"]["paint_samples"]
assert painted > 0, painted
keys("y")  # leave: commits the mesh, keeps the volume
assert state()["mode"] != "sculpt_voxel", state()["mode"]
keys("y")  # back in, straight to voxels, from the stored volume
assert state()["mode"] == "sculpt_voxel", state()["mode"]
assert any("as you left it" in m for m in state()["messages"][-4:]), \
    state()["messages"][-4:]
assert state()["sculpt"]["paint_samples"] == painted, \
    (state()["sculpt"]["paint_samples"], painted)
keys("y")
keys("ctrl+s")
project = Path(sys.argv[2]) / "organic.andcc"
assert project.exists(), project
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
app.call("select", objects=[mesh])
keys("kp_period", "y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
assert any("as you left it" in m for m in state()["messages"][-4:]), \
    state()["messages"][-4:]
assert state()["sculpt"]["paint_samples"] == painted, \
    (state()["sculpt"]["paint_samples"], painted)
print("PASS: the voxel sculpt and its paint come back on re-entry and "
      "after saving and reopening")
