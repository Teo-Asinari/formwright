#!/usr/bin/env python3
"""F1 parented bake: the low- and high-poly of a benchmark go into one
collection, which is then rotated and scaled. Tangent-space maps must not
depend on where the pair stands, the world-space normal map must follow the
parent, and undo and reopen must bring back the same maps.

Usage: verify_workflow_parented.py AGENT_DIR FIXTURE_DIR organic|hard-surface

AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/<asset>.obj.
Changes, saves and reopens that disposable project; never use a working app.
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bake_flow  # noqa: E402
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

agent_dir, fixture_dir, asset = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
app = Formwright(agent_dir)
low, high = {"organic": ("Organic_Low", "Organic_High"),
             "hard-surface": ("Hard_Low", "Hard_High")}[asset]


def state():
    return app.call("state", timeout=180)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def objects():
    return {o["name"]: o for o in state()["objects"]}


def bake():
    return state()["paint_bake"]


def samples(snapshot, name):
    return snapshot["maps"][name]["samples"]


def covered(snapshot):
    coverage = samples(snapshot, "coverage")
    return [i for i in range(8) if coverage[i * 4] > .9]


def tangent_close(a, b, tolerance=.02):
    """The normal and height maps agree wherever both bakes covered."""
    where = set(covered(a)) & set(covered(b))
    assert where, "no covered sample in common"
    per_map = {}
    for name in ("normal", "height"):
        per_map[name] = max(abs(samples(a, name)[i * 4 + c] -
                                samples(b, name)[i * 4 + c])
                            for i in where for c in range(3))
    worst = max(per_map.values())
    return worst < tolerance, per_map


def rebake_in_paint():
    app.call("select", objects=[low])
    keys("p", "ctrl+g")
    snapshot = bake()
    assert snapshot["current"], snapshot
    return snapshot


def leave_paint():
    keys("tab")
    assert state()["mode"] == "object", state()["mode"]


# --- reference bake, unparented --------------------------------------------
app.call("set", values={"panel.world_editor": False, "panel.outliner": True,
                        "panel.properties": True})
app.call("select", objects=[low])
keys("kp_period", "p")
bake_flow.bake(app)
reference = bake()
assert reference["source"] >= 0 and reference["current"], reference
leave_paint()

# --- parent both into a new collection by pointer input --------------------
before = {o["index"] for o in objects().values()}
scale = state()["ui_scale"]


def click(rect):
    x, y, w, h = rect
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                         (y + h / 2) * scale]}])


click(next(c["rect"] for c in state()["workspace"]["controls"]
           if c["label"] == "New Collection"))
collection = next(o for o in objects().values() if o["index"] not in before)
app.call("select", objects=[low, high])
rows = {r["name"]: r for r in state()["workspace"]["outliner_rows"]}
src, dst = rows[low]["rect"], rows[collection["name"]]["rect"]
app.call("mouse", actions=[{"drag": [[(src[0] + 90) * scale,
                                      (src[1] + src[3] / 2) * scale],
                                     [(dst[0] + 90) * scale,
                                      (dst[1] + dst[3] / 2) * scale]]}])
app.call("wait", frames=5)
parented = objects()
assert parented[low]["parent"] == collection["index"], parented[low]
assert parented[high]["parent"] == collection["index"], parented[high]

# --- transform the parent: rotate and scale uniformly ----------------------
app.call("select", objects=[collection["name"]])
keys("r", "z", "9", "0", "enter")
keys("r", "x", "3", "0", "enter")
keys("s", "1", ".", "5", "enter")
rotated = rebake_in_paint()
assert rotated["generation"] > reference["generation"], (
    "parent transform reused stale maps", reference["generation"],
    rotated["generation"])
assert rotated["source"] == reference["source"], rotated["source"]
ok, worst = tangent_close(reference, rotated, .002)
print("rotated+scaled parent: tangent-space difference", worst)
assert ok, ("tangent-space bake depends on the parent transform", worst)
world_shift = max(abs(a - b) for a, b in zip(
    samples(rotated, "world_normal"), samples(reference, "world_normal")))
assert world_shift > .1, ("world-space normals ignored the parent rotation",
                          world_shift)
leave_paint()

# --- undo the parent transforms --------------------------------------------
keys("ctrl+z", "ctrl+z", "ctrl+z")
undone = rebake_in_paint()
ok, worst = tangent_close(reference, undone, .005)
assert ok, ("undo did not restore the bake", worst)
assert all(abs(a - b) < .005 for a, b in zip(
    samples(undone, "world_normal"), samples(reference, "world_normal"))), \
    "undo did not restore the world-space normals"
leave_paint()
keys("ctrl+shift+z", "ctrl+shift+z", "ctrl+shift+z")
redone = rebake_in_paint()
ok, worst = tangent_close(rotated, redone, .005)
assert ok, ("redo did not restore the parented bake", worst)

# --- save and reopen keeps the hierarchy, transform and bake ---------------
keys("ctrl+s")
saved_objects = {n: (o["parent"], o.get("world_center", [0, 0, 0]))
                 for n, o in objects().items()}
project = fixture_dir / f"{asset}.andcc"
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
reopened_objects = {n: (o["parent"], o.get("world_center", [0, 0, 0]))
                    for n, o in objects().items()}
for name in (low, high, collection["name"]):
    parent, center = saved_objects[name]
    again_parent, again_center = reopened_objects[name]
    assert again_parent == parent, (name, parent, again_parent)
    assert math.dist(center, again_center) < 1e-4, (name, center,
                                                     again_center)
reopened = rebake_in_paint()
assert reopened["source"] == rotated["source"], reopened["source"]
ok, worst = tangent_close(rotated, reopened, .005)
assert ok, ("reopened parented bake differs", worst)
print(f"PASS {asset}: parented bake invariant under parent rotation/scale, "
      "world normals follow the parent, undo/redo and reopen restore it")
