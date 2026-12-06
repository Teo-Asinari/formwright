#!/usr/bin/env python3
"""Verify Planar Cut by input on an isolated transformed, two-material cube.

Launch the fixture in a separate headless viewport, then pass its agent folder.
The test saves that fixture's project; never use an agent on a user's project.
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])


def state():
    return app.call("state", timeout=30)


def objects():
    return {o["name"]: o for o in state()["objects"] if not o["deleted"]}


def drag():
    w, h = state()["screen"]
    app.call("mouse", actions=[{"drag": [[w * .42, h * .25],
                                         [w * .58, h * .75]],
                                "button": "left", "steps": 12}])
    assert state()["mesh_edit"]["ready"], "cut line did not create a plane"


app.call("set", values={"shading": "solid", "panel.world_editor": False,
                        "panel.outliner": False, "panel.properties": False})
app.call("select", objects=["Cut Cube"])
app.call("set", values={"object.flat_shading": True})
app.call("keys", keys=["g", "z", "2", "enter", "r", "x", "3", "5", "enter",
                       "s", "y", "2", "enter", "kp_period"])
before = objects()["Cut Cube"]
assert before["rotation"] != [0, 0, 0] and before["scale"] != [1, 1, 1], before
app.call("set", values={"panel.outliner": True})
app.call("keys", keys=["f3", "k"])
assert state()["mesh_edit"]["cut"], "K was taken by the outliner"
assert state()["mesh_edit"]["caps"], "caps must default on"
app.call("keys", keys=["c"])
assert not state()["mesh_edit"]["caps"]
app.call("keys", keys=["c"])
drag()
for key, axis in (("x", 0), ("y", 1), ("z", 2), ("z", -1)):
    app.call("keys", keys=[key])
    assert state()["mesh_edit"]["axis"] == axis
app.call("keys", keys=["escape"])
assert not state()["mesh_edit"]["cut"]
assert objects()["Cut Cube"]["first_draw"] == before["first_draw"]
assert len(objects()) == 2
print("PASS: cut preview, cap toggle, axis constraints and cancellation", flush=True)

app.call("keys", keys=["k"])
drag()
app.call("keys", keys=["enter"])
assert not state()["mesh_edit"]["cut"], state()["messages"][-3:]
a, b = objects()["Cut Cube"], objects()["Cut Cube.001"]
assert a["first_draw"] != before["first_draw"]
assert a["draws"] == b["draws"] == 2, "cut lost material slots"
for prop in ("parent", "rotation", "scale", "world_axes", "flat_shading"):
    assert a[prop] == b[prop] == before[prop], (prop, a[prop], b[prop], before[prop])
assert math.dist(a["world_origin"], before["world_origin"]) < 1e-5
assert math.dist(b["world_origin"], before["world_origin"]) < 1e-5
print("PASS: two objects retain materials, parent, transforms and shading", flush=True)

app.call("keys", keys=["ctrl+z"])
assert "Cut Cube.001" not in objects()
assert objects()["Cut Cube"]["first_draw"] == before["first_draw"]
app.call("keys", keys=["ctrl+shift+z"])
assert objects()["Cut Cube"]["first_draw"] == a["first_draw"]
assert objects()["Cut Cube.001"]["first_draw"] == b["first_draw"]
print("PASS: cut is a single undo/redo step", flush=True)

app.call("keys", keys=["f3"])
app.call("set", values={"panel.outliner": False})
app.call("select", objects=["Cut Cube.001"])
centers = {name: obj["world_center"] for name, obj in objects().items()}
app.call("keys", keys=["g", "x", "1", "enter"])
assert math.dist(objects()["Cut Cube"]["world_center"], centers["Cut Cube"]) < 1e-5
assert math.dist(objects()["Cut Cube.001"]["world_center"], centers["Cut Cube.001"]) > 1e-4
app.call("keys", keys=["ctrl+z", "ctrl+s"])
project = state()["project"]
assert not state()["unsaved"], state()["messages"][-3:]
app.call("open", path=project, force=True)
app.call("wait", frames=5)
assert objects()["Cut Cube"]["draws"] == objects()["Cut Cube.001"]["draws"] == 2
assert objects()["Cut Cube.001"]["flat_shading"]
print("PASS: halves transform independently and survive save/reopen", flush=True)
