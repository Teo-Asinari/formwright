#!/usr/bin/env python3
"""Voxel paint outlives voxel sculpt (PreviewScene::vertex_materials).

Paint red into the clay, leave voxel sculpt, and the committed mesh is red
in Material and Path Traced shading, and still red after saving and
reopening the project.

Usage: probe_vertex_paint.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture.
"""
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

app = Formwright(sys.argv[1])
out = Path(tempfile.mkdtemp(prefix="vertex-paint-"))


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


def stroke():
    w, h = state()["screen"]
    for dy in (0.47, 0.5, 0.53):
        app.call("stroke", strokes=[{"points": [[w * .44, h * dy, 1],
                                                [w * .56, h * dy, 1]]}])
    app.call("wait", frames=3)


def shown(name):
    return any(o["name"] == name and not o.get("deleted", False)
               for o in state()["objects"])


def hide_twin():
    """The fixture's high-poly twin encloses the sculpted low-poly mesh:
    delete it, so the view shows the sculpt."""
    high = next((o["name"] for o in state()["objects"]
                 if "High" in o["name"] and not o.get("deleted", False)), None)
    if high is None:
        return
    app.call("select", objects=[high])
    keys("x", "return")
    assert not shown(high), "twin still there"


def wait_red(label, seconds):
    """Path tracing converges, and the RTX tracer may still be starting."""
    end = time.time() + seconds
    while True:
        value = redness(shot(label))
        if value > 0.15 or time.time() > end:
            return value
        time.sleep(2)


app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False,
                        "shading": "solid"})
hide_twin()
mesh = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
app.call("select", objects=[mesh])
keys("kp_period")
plain = redness(shot("plain"))
assert plain < 0.02, plain
keys("y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
app.call("set", values={"sculpt.tool": "paint", "paint.color": [0.9, 0.1, 0.1],
                        "voxel_paint.depth": 2})
stroke()
assert redness(shot("sculpting")) > 0.15, "paint did not show while sculpting"

keys("y")  # leave voxel sculpt: the mesh is committed
assert state()["mode"] != "sculpt_voxel", state()["mode"]
solid = redness(shot("solid"))
assert solid > 0.15, ("paint gone from the committed mesh (Solid)", solid)
app.call("set", values={"shading": "material"})
material = redness(shot("material"))
assert material > 0.15, ("paint gone in Material shading", material)
app.call("set", values={"shading": "path traced"})
traced = wait_red("traced", 120)
assert traced > 0.15, ("paint gone in Path Traced shading", traced)
print(f"PASS: the committed mesh keeps its voxel paint "
      f"(solid {solid:.2f}, material {material:.2f}, traced {traced:.2f})")

app.call("set", values={"shading": "material"})
keys("ctrl+s")
project = Path(sys.argv[2]) / "organic.andcc"
assert project.exists(), project
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
app.call("set", values={"panel.world_editor": False, "panel.properties": False,
                        "panel.tools": False, "panel.outliner": False,
                        "shading": "material"})
hide_twin()
app.call("select", objects=[mesh])
keys("kp_period")
reopened = redness(shot("reopened"))
assert reopened > 0.15, ("paint lost on save and reopen", reopened)
print(f"PASS: the paint is saved with the project ({reopened:.2f})")
