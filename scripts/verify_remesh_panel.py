#!/usr/bin/env python3
"""Exercise the Remesh section of the Properties panel by real mouse input, in
Object mode and Surface Sculpt, on an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_remesh_panel.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})
prefix = sys.argv[2]


def state():
    return app.call("state")


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        raise SystemExit(1)


def controls():
    return state()["workspace"]["controls"]


def find(label):
    for c in sorted(controls(), key=lambda c: not c["popup"]):
        if c["label"].startswith(label):
            return c
    raise SystemExit("no control: " + label + "\n" +
                     ", ".join(c["label"] for c in controls()))


def has(label):
    return any(c["label"].startswith(label) for c in controls())


def click(label):
    x, y, w, h = find(label)["rect"]
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": "left"}])
    app.call("wait", frames=8)


def type_voxel(text):
    click("Remesh voxel size")
    app.call("keys", keys=list(text) + ["return"])
    app.call("wait", frames=4)


def shot(name):
    app.call("screenshot", path=prefix + name + ".png")


def message():
    last = state()["messages"]
    return last[-1] if last else ""


# --- Object mode
app.call("wait", frames=10)
click("Object")
check(has("Remesh voxel size"), "the Object tab has the voxel size")
check(has("Voxel Remesh"), "and the button")
type_voxel("0.05")
shot("object")
print("before:", message())
click("Voxel Remesh")
if has("Confirm Voxel Remesh"):
    print("armed:", message())
    shot("object_armed")
    click("Confirm Voxel Remesh")
print("after:", message())
check("emesh" in message(), "the button remeshes the object")
shot("object_done")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=6)

# --- Surface Sculpt
x, y, w, h = next(c for c in controls() if c["dropdown"])["rect"]
s = state()["ui_scale"]
app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                            "button": "left"}])
app.call("wait", frames=8)
click("Sculpt")
app.call("wait", frames=20)
if not find("Surface")["active"]:
    click("Surface")
    app.call("wait", frames=20)
check(has("Remesh voxel size"), "Surface Sculpt's Tool tab has the voxel size")
y = find("Remesh voxel size")["rect"][1]
check(y < find("Draw")["rect"][1], "above the brushes, with no scrolling")
type_voxel("2")
check(abs(find("Remesh voxel size")["value"] - 2) < 0.00001,
      "a coarse size is accepted without a mesh-relative upper ceiling")
type_voxel("0.05")
check(abs(find("Remesh voxel size")["value"] - 0.05) < 0.00001,
      "the cell size can exceed one thirty-second of the mesh extent")
shot("surface")
click("Voxel Remesh")
if has("Confirm Voxel Remesh"):
    click("Confirm Voxel Remesh")
print("after:", message())
check("Remeshed surface" in message(), "the button remeshes the surface")
shot("surface_done")
chosen_voxel = find("Remesh voxel size")["value"]
click("Voxel")
app.call("wait", frames=20)
check(not has("Remesh voxel size"), "Voxel Sculpt has none")
radius = app.call("get", names=["voxel_brush.radius"])["voxel_brush.radius"]
check(abs(radius / chosen_voxel - 10) < 0.001,
      "Voxel mode uses the displayed remesh size and sizes its brush from it")
check(has("Coarser voxels") and has("Finer voxels"),
      "Voxel Sculpt exposes density controls")
click("Coarser voxels")
app.call("wait", frames=20)
click("Surface")
app.call("wait", frames=20)
coarse_voxel = find("Remesh voxel size")["value"]
check(coarse_voxel > chosen_voxel,
      "coarsening voxels carries the larger size back to Surface mode")
click("Voxel")
app.call("wait", frames=20)
radius = app.call("get", names=["voxel_brush.radius"])["voxel_brush.radius"]
check(abs(radius / coarse_voxel - 10) < 0.001,
      "a second conversion keeps the coarser size")
app.call("keys", keys=["y"])
app.call("wait", frames=8)
click("Object")
check(abs(find("Remesh voxel size")["value"] - 0.05) < 0.00001,
      "sculpt density leaves Object mode's independent remesh size intact")
app.call("keys", keys=["y"] + ["-"] * 24)
check("density 1 across" in message(),
      "Coarser passes below 32 and does not stall at two cells across")
app.call("keys", keys=["="])
check("density 2 across" in message(),
      "Finer can increase density again from one cell across")
print("all passed")
