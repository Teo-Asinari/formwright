#!/usr/bin/env python3
"""Check voxel sizing through real controls on an isolated default-cube app.

Usage: verify_sculpt_voxel_defaults.py AGENT_DIR
Creates/sculpts disposable geometry. Never use a working user session.
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})


def state():
    return app.call("state", timeout=30)


def keys(*chords):
    app.call("keys", keys=list(chords))


def voxel_control():
    return next(c for c in state()["workspace"]["controls"]
                if c["label"] == "Remesh voxel size")


def check_voxel(expected):
    value = voxel_control()["value"]
    assert math.isclose(value, expected, rel_tol=1e-4), (value, expected)


def type_voxel(text, confirm):
    x, y, w, h = voxel_control()["rect"]
    scale = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                         (y + h / 2) * scale],
                                "button": "left", "mods": "ctrl"}])
    keys("ctrl+a")
    app.call("text", text=text)
    keys("enter" if confirm else "escape")


app.call("set", values={"shading": "solid", "panel.world_editor": False,
                        "panel.properties": True})
app.call("select", objects=["Cube"])
keys("shift+d", "s", "1", "0", "0", "enter")
large = next(o["name"] for o in state()["objects"] if o["selected"])
assert large != "Cube"
app.call("select", objects=["Cube"])
keys("y")
check_voxel(1 / 96)
print("PASS: unit cube starts at 96 cells across", flush=True)
keys("=")
check_voxel(1 / 120)
type_voxel("0.02", False)
check_voxel(1 / 120)
type_voxel("0.02", True)
check_voxel(0.02)
keys("d")
assert state()["mode"] == "sculpt_voxel"
keys("d")
check_voxel(0.02)
print("PASS: finer control, typed cancel and explicit size survive conversion",
      flush=True)
keys("y")
app.call("select", objects=[large])
keys("y")
check_voxel(100 / 96)
keys("d")
assert state()["mode"] == "sculpt_voxel"
keys("d")
check_voxel(100 / 96)
print("PASS: 100x transformed mesh resets to scaled automatic size and converts",
      flush=True)
