#!/usr/bin/env python3
"""Check high/low bake preservation on an isolated hard-surface benchmark.

Open hard-surface.obj from make_workflow_fixtures.py in a hidden viewport.
Usage: verify_workflow_bake.py AGENT_DIR
Leaves disposable changes in the isolated session; never use a working app.
"""
import math
import sys

import bake_flow  # noqa: E402
from formwright_agent import Formwright

app = Formwright(sys.argv[1])


def state():
    return app.call("state", timeout=120)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=180)


def bake():
    return state()["paint_bake"]


def front_normal(snapshot):
    samples = snapshot["maps"]["world_normal"]["samples"]
    coverage = snapshot["maps"]["coverage"]["samples"]
    assert coverage[0] > .9, coverage[:4]
    return [2 * value - 1 for value in samples[:3]]


app.call("select", objects=["Hard_Low"])
app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.tools": False})
keys("p")
bake_flow.bake(app)
keys("ctrl+g")
before = bake()
assert "normal" in before["maps"] and before["source"] >= 0, before
assert math.dist(front_normal(before), [math.sin(.4), 0, math.cos(.4)]) < .02
app.call("wait", frames=10)
assert bake()["generation"] == before["generation"], "idle frames rebake"

keys("tab")
app.call("select", objects=["Hard_Low", "Hard_High"])
keys("s", "x", "2", "enter")
app.call("select", objects=["Hard_Low"])
keys("p", "ctrl+shift+i", "escape")
after = bake()
assert after["generation"] > before["generation"], (
    "world transform reused stale bake maps",
    before["generation"], after["generation"],
    before["transform_revision"], after["transform_revision"])
expected = [math.sin(.4) / 2, 0, math.cos(.4)]
length = math.sqrt(sum(v * v for v in expected))
expected = [v / length for v in expected]
assert math.dist(front_normal(after), expected) < .02, (
    "nonuniform scale must use inverse-transpose normals",
    front_normal(after), expected)
assert after["maps"]["world_normal"]["hash"] != before["maps"]["world_normal"]["hash"]
assert after["undo_count"] >= before["undo_count"] > 0, "rebake erased paint history"
app.call("wait", frames=10)
assert bake()["generation"] == after["generation"], "settled frames rebake"
keys("tab", "ctrl+z")
app.call("select", objects=["Hard_Low"])
keys("p", "ctrl+shift+i", "escape")
restored = bake()
assert restored["maps"]["world_normal"]["hash"] == before["maps"]["world_normal"]["hash"]
assert restored["generation"] > after["generation"]
# A mirrored transform must reverse the normal's X component, retain
# outward Z, and update the maps without erasing the existing paint history.
keys("tab")
app.call("select", objects=["Hard_Low", "Hard_High"])
keys("s", "x", "-", "1", "enter")
app.call("select", objects=["Hard_Low"])
keys("p", "ctrl+shift+i", "escape")
mirrored = bake()
assert math.dist(front_normal(mirrored), [-math.sin(.4), 0, math.cos(.4)]) < .02
assert mirrored["current"] and mirrored["generation"] > restored["generation"]
print("PASS: transformed high/low bake, inverse-transpose normals, "
      "mirrored scale, retained paint undo, idle reuse and map restoration")
