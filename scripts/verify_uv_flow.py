#!/usr/bin/env python3
"""Check UV controls, atlas layout and history on an isolated Cut Cube fixture.

Usage: verify_uv_flow.py AGENT_DIR [SCREENSHOT_PREFIX]
The fixture is saved/reopened. Never point this at a user's working session.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2] if len(sys.argv) > 2 else None


def state():
    return app.call("state", timeout=30)


def uv():
    return state()["uv"]


def click(point):
    scale = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [v * scale for v in point],
                                "button": "left"}])


def control(label, header=False):
    controls = state()["workspace"]["controls"]
    return next(c for c in controls if c["label"] == label and
                (not header or c["rect"][1] < 40))


def press_control(label, header=False):
    x, y, w, h = control(label, header)["rect"]
    click((x + w / 2, y + h / 2))


def clear():
    press_control("Object", header=True)
    press_control("Clear UVs")


def drag(start, end):
    scale = state()["ui_scale"]
    app.call("mouse", actions=[{"drag": [[v * scale for v in start],
                                         [v * scale for v in end]],
                                "button": "left", "steps": 8}])


def pick():
    x, y, w, h = uv()["rect"]
    for v in (.3, .5, .7, .15, .85):
        for u in (.3, .5, .7, .15, .85):
            click((x + u * w, y + v * h))
            current = uv()
            if current["selected"] < 0:
                continue
            cx, cy = current["gizmo_center"]
            arm = current["gizmo_arm"]
            if x + 12 < cx < x + w - arm - 16 and y + arm + 16 < cy < y + h - 12:
                return current
    raise AssertionError("fixture has no visible island with room for handles")


def screenshot(suffix):
    if prefix:
        target = str(Path(prefix + suffix + ".png").resolve())
        app.call("screenshot", path="\\\\wsl.localhost\\Ubuntu" + target.replace("/", "\\"))


app.call("set", values={"shading": "solid", "render.gpu": False,
                        "panel.world_editor": False, "panel.outliner": False,
                        "panel.properties": False, "panel.tools": False})
app.call("select", objects=["Cut Cube"])
if not uv()["active"]:
    app.call("keys", keys=["escape", "tab"])
if uv()["islands"]:
    clear()
empty = uv()
assert empty["islands"] == 0
app.call("keys", keys=["alt+u"])
initial = uv()
assert initial["islands"] > 0
app.call("keys", keys=["ctrl+z"])
assert uv()["mapping_hash"] == empty["mapping_hash"]
app.call("keys", keys=["ctrl+shift+z"])
assert uv()["mapping_hash"] == initial["mapping_hash"]
print("PASS: unwrap undo/redo restores exact UV mapping", flush=True)

for kind in ("move", "scale", "rotate"):
    current = pick()
    screenshot("-handles-" + kind)
    cx, cy = current["gizmo_center"]
    arm = current["gizmo_arm"]
    start = (cx, cy) if kind == "move" else ((cx + arm, cy) if kind == "scale" else (cx, cy - arm))
    drag(start, (start[0] + 16, start[1] + 10))
    changed = uv()
    assert changed["mapping_hash"] != current["mapping_hash"], kind
    assert changed["geometry_hash"] == current["geometry_hash"], kind
    app.call("keys", keys=["ctrl+z"])
    assert uv()["mapping_hash"] == current["mapping_hash"], kind
    app.call("keys", keys=["ctrl+shift+z"])
    assert uv()["mapping_hash"] == changed["mapping_hash"], kind
    print("PASS:", kind, "handle and undo/redo", flush=True)

before = uv()
press_control("Object", header=True)
screenshot("-menu")
press_control("Clear UVs")
cleared = uv()
assert cleared["islands"] == 0
assert cleared["geometry_hash"] == before["geometry_hash"]
app.call("keys", keys=["ctrl+z"])
assert uv()["mapping_hash"] == before["mapping_hash"]
app.call("keys", keys=["ctrl+shift+z"])
assert uv()["mapping_hash"] == cleared["mapping_hash"]
app.call("keys", keys=["ctrl+z"])
print("PASS: Clear UVs preserves geometry and supports undo/redo", flush=True)

before = uv()
app.call("keys", keys=["shift+u"])
app.call("wait", frames=30)
after = uv()
assert after["islands"] > 0
app.call("keys", keys=["ctrl+z"])
assert uv()["mapping_hash"] == before["mapping_hash"]
app.call("keys", keys=["ctrl+shift+z"])
assert uv()["mapping_hash"] == after["mapping_hash"]
print("PASS: xatlas unwrap participates in undo/redo", flush=True)

clear()
cleared = uv()
app.call("keys", keys=["ctrl+s"])
project = state()["project"]
assert not state()["unsaved"], state()["messages"][-3:]
app.call("open", path=project, force=True)
app.call("select", objects=["Cut Cube"])
if not uv()["active"]:
    app.call("keys", keys=["tab"])
assert uv()["islands"] == 0
assert uv()["mapping_hash"] == cleared["mapping_hash"]
assert uv()["geometry_hash"] == cleared["geometry_hash"]
print("PASS: cleared layout survives save/reopen", flush=True)

# The docked square leaves room for the tool shelf. The enlarged square owns
# pointer input over any ordinary controls underneath, while menus stay above it.
app.call("set", values={"panel.tools": True, "panel.outliner": True,
                        "panel.properties": True})
app.call("keys", keys=["alt+u"])
for zoomed in (False, True):
    if zoomed:
        app.call("keys", keys=["ctrl+="] * 4)
    current = state()
    scale = current["ui_scale"]
    width, height = (v / scale for v in current["screen"])
    x, y, w, h = current["uv"]["rect"]
    assert y >= 96 and y + h + 72 <= height - 32 + 1
    shelf = control("Unwrap")["rect"]
    assert x >= shelf[0] + shelf[2], (x, shelf)
    screenshot("-docked" + ("-zoomed" if zoomed else ""))
    app.call("keys", keys=["i"])
    enlarged = uv()
    assert enlarged["atlas"] == "large"
    x, y, w, h = enlarged["rect"]
    assert y >= 96 and y + h + 72 <= height - 32 + 1
    r = control("Clear UVs")["rect"]
    left, right = max(x, r[0]), min(x + w, r[0] + r[2])
    top, bottom = max(y, r[1]), min(y + h, r[1] + r[3])
    if right > left and bottom > top:
        before = uv()["mapping_hash"]
        click(((left + right) / 2, (top + bottom) / 2))
        assert uv()["mapping_hash"] == before, "hidden Clear UVs received atlas click"
    press_control("Object", header=True)
    assert state()["workspace"]["menu"] == 3
    screenshot("-large-menu" + ("-zoomed" if zoomed else ""))
    app.call("keys", keys=["escape", "i", "i"])
    assert uv()["atlas"] == "docked"
app.call("keys", keys=["ctrl+0"])
print("PASS: atlas placement, enlarged-canvas input and menus at two UI scales", flush=True)
