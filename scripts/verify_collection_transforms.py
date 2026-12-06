#!/usr/bin/env python3
"""Exercise a selected collection's G/R/S and undo on an isolated app.

Usage: verify_collection_transforms.py AGENT_DIR [OBJECT_A OBJECT_B]
Creates a collection and reparents two meshes into it by pointer input.
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])


def state():
    return app.call("state")


def objects():
    return {obj["name"]: obj for obj in state()["objects"]}


def click(rect):
    x, y, w, h = rect
    scale = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                         (y + h / 2) * scale], "button": "left"}])


app.call("set", values={"panel.world_editor": False, "panel.outliner": True,
                        "panel.properties": True, "shading": "solid"})
mesh_names = [name for name, obj in objects().items() if obj["draws"] > 0]
names = sys.argv[2:4] or mesh_names[:2]
assert len(names) == 2, "fixture needs two meshes"
old_indices = {obj["index"] for obj in objects().values()}
click(next(c["rect"] for c in state()["workspace"]["controls"]
           if c["label"] == "New Collection"))
collection = next(obj for obj in objects().values() if obj["index"] not in old_indices)
app.call("select", objects=names)
rows = {row["name"]: row for row in state()["workspace"]["outliner_rows"]}
source, destination = rows[names[0]]["rect"], rows[collection["name"]]["rect"]
scale = state()["ui_scale"]
app.call("mouse", actions=[{"drag": [[(source[0] + 90) * scale,
                                     (source[1] + source[3] / 2) * scale],
                                    [(destination[0] + 90) * scale,
                                     (destination[1] + destination[3] / 2) * scale]],
                            "button": "left"}])
app.call("wait", frames=5)
assert all(objects()[name]["parent"] == collection["index"] for name in names)
app.call("select", objects=[collection["name"]])


def centers():
    current = objects()
    return {name: current[name]["world_center"] for name in names}


def same(a, b):
    return all(math.dist(a[name], b[name]) < 1e-4 for name in names)


def distance(points):
    return math.dist(points[names[0]], points[names[1]])


before = centers()
app.call("keys", keys=["g", "z", "1", "enter"])
moved = centers()
for name in names:
    delta = [moved[name][i] - before[name][i] for i in range(3)]
    assert abs(delta[0]) < 1e-4 and delta[1] > 0 and abs(delta[2]) < 1e-4
print("PASS: collection G Z moves both members vertically", flush=True)
app.call("keys", keys=["r", "z", "9", "0", "enter"])
rotated = centers()
assert not same(rotated, moved)
assert abs(distance(rotated) - distance(moved)) < 1e-4
assert all(abs(rotated[name][1] - moved[name][1]) < 1e-4 for name in names)
print("PASS: collection R Z rotates about a shared vertical pivot", flush=True)
app.call("keys", keys=["s", "2", "enter"])
assert abs(distance(centers()) - distance(rotated) * 2) < 1e-4
print("PASS: collection scale stretches member spacing", flush=True)
for expected in (rotated, moved, before):
    app.call("keys", keys=["ctrl+z"])
    assert same(centers(), expected), "group gesture was not one undo step"
app.call("keys", keys=["g", "x", "2", "escape"])
assert same(centers(), before)
print("PASS: collection gestures undo and cancel as a group", flush=True)
