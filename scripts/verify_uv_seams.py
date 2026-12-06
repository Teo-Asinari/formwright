#!/usr/bin/env python3
"""Check UV seam clearing on an isolated Cut Cube fixture.

The fixture must start with zero UVs, one marked mesh edge, and one unrelated
seam. This saves/reopens the fixture; never use a working user session.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])


def state():
    return app.call("state", timeout=30)


def uv():
    return state()["uv"]


def press(label, header=False):
    s = state()
    c = max((c for c in s["workspace"]["controls"] if c["label"] == label
             and (not header or c["rect"][1] < 40)),
            key=lambda c: c["popup"])
    x, y, w, h = c["rect"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s["ui_scale"],
                                         (y + h / 2) * s["ui_scale"]],
                                "button": "left"}])


def clear():
    press("Object", True)
    press("Clear UVs")


def check(marks, total):
    u = uv()
    assert (u["seam_marks"], u["scene_seams"]) == (marks, total), u
    return u


app.call("set", values={"shading": "solid", "render.gpu": False,
                        "panel.world_editor": False, "panel.outliner": False,
                        "panel.properties": False, "panel.tools": True})
app.call("select", objects=["Cut Cube"])
if not uv()["active"]:
    app.call("keys", keys=["escape", "tab"])
initial = check(1, 2)
assert initial["islands"] == 0
labels = {c["label"] for c in state()["workspace"]["controls"]
          if 95 < c["rect"][1] < 270 and c["rect"][0] < 190}
assert {"Unwrap", "Unwrap (xatlas)", "Clear UVs", "Seam Path"} <= labels, labels
assert not labels & {"Move", "Rotate", "Scale", "Sculpt", "Paint", "Planar Cut", "Add"}, labels
if not uv()["seam_tool"]:
    press("Seam Path")
assert 0 < uv()["path_corners"] <= initial["triangles"] * 3
clear()
empty = check(0, 1)
assert empty["geometry_hash"] == initial["geometry_hash"]
app.call("keys", keys=["ctrl+z"])
check(1, 2)
app.call("keys", keys=["ctrl+shift+z"])
check(0, 1)
app.call("keys", keys=["ctrl+z"])
print("PASS: UV-only shelf, local path graph, seam-only clear/undo/redo", flush=True)

app.call("keys", keys=["alt+u"])
before = check(1, 2)
assert before["islands"] > 0
clear()
cleared = check(0, 1)
assert cleared["islands"] == 0
assert cleared["geometry_hash"] == before["geometry_hash"]
app.call("keys", keys=["ctrl+z"])
assert check(1, 2)["mapping_hash"] == before["mapping_hash"]
app.call("keys", keys=["ctrl+shift+z"])
assert check(0, 1)["mapping_hash"] == cleared["mapping_hash"]
print("PASS: one undo/redo restores both UV layout and seam marks", flush=True)
app.call("keys", keys=["ctrl+s"])
project = state()["project"]
assert not state()["unsaved"]
app.call("open", path=project, force=True)
app.call("select", objects=["Cut Cube"])
if not uv()["active"]:
    app.call("keys", keys=["tab"])
after = check(0, 1)
assert after["mapping_hash"] == cleared["mapping_hash"]
assert after["geometry_hash"] == cleared["geometry_hash"]
print("PASS: save/reopen retains cleared UVs and unrelated seam", flush=True)
