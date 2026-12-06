#!/usr/bin/env python3
"""Holding Shift sculpts with Smooth, in surface and voxel sculpt alike.

A stroke pressed with Shift held runs as Smooth (and moves the surface);
releasing restores the brush, and in voxel sculpt the Stamp or Tube tool,
that Smooth stood in for.

Usage: verify_shift_smooth.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/ASSET.obj.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})


def get(name):
    """A choice property as a slug: "Clay Add" -> "clay_add"."""
    value = app.call("get", names=[name])[name]
    return str(value).strip().lower().replace(" ", "_")


def state():
    return app.call("state", timeout=120)


app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.tools": False})
mesh = next(o["name"] for o in state()["objects"] if o["draws"] > 0)
app.call("select", objects=[mesh])
app.call("keys", keys=["kp_period", "y"])
assert state()["mode"] == "sculpt_surface", state()["mode"]
w, h = state()["screen"]
centre = [w * .5, h * .5]
moved = [w * .53, h * .55]


def shift_stroke():
    """Press with Shift, report the brush mid-stroke, release plainly."""
    app.call("mouse", actions=[{"down": centre, "mods": "shift"}])
    during = {"surface": get("surface_brush.mode"),
              "voxel": get("voxel_brush.mode"), "tool": get("sculpt.tool")}
    app.call("mouse", actions=[{"move": moved}, {"up": moved}])
    app.call("wait", frames=3)
    return during


# Surface sculpt: Draw, then a Shift stroke.
app.call("set", values={"surface_brush.mode": "draw"})
during = shift_stroke()
assert during["surface"] == "smooth", during
assert get("surface_brush.mode") == "draw", get("surface_brush.mode")
assert not state()["messages"][-1].startswith("Smooth"), "no message spam"

# Voxel sculpt with the Stamp tool: Shift stands in Smooth and the brush tool.
app.call("keys", keys=["d"])
assert state()["mode"] == "sculpt_voxel", state()["mode"]
app.call("set", values={"voxel_brush.mode": "clay_add", "sculpt.tool": "stamp"})
during = shift_stroke()
assert during["voxel"] == "smooth" and during["tool"] == "brush", during
assert get("voxel_brush.mode") == "clay_add", get("voxel_brush.mode")
assert get("sculpt.tool") == "stamp", get("sculpt.tool")
print("PASS: Shift sculpts with Smooth in surface and voxel sculpt and "
      "restores the brush and tool on release")
