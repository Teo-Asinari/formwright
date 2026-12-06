#!/usr/bin/env python3
"""Check rendered seam markers on an isolated transformed Cut Cube fixture.

Usage: verify_uv_seam_markers.py AGENT_DIR [SCREENSHOT_PREFIX]
Requires Pillow. Does not save the fixture. Never use a working user session.
"""
import math
import sys
from pathlib import Path
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2] if len(sys.argv) > 2 else "/tmp/formwright-seam-marker"


def state():
    return app.call("state", timeout=30)


def mouse(kind, point):
    app.call("mouse", actions=[{kind: point, "button": "left"}])


def image_at(suffix):
    path = str(Path(prefix + suffix + ".png").resolve())
    app.call("screenshot", path="\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\"))
    return Image.open(path).convert("RGB")


def check_marker(image, point, green=False):
    x, y = map(round, point)
    pixels = [image.getpixel((i, j)) for j in range(y - 3, y + 4)
              for i in range(x - 3, x + 4)]
    if green:
        count = sum(g > r + 20 and g > b + 10 for r, g, b in pixels)
    else:
        count = sum(min(p) > 170 and max(p) - min(p) < 20 for p in pixels)
    assert count >= 9, (point, green, count)


app.call("set", values={"shading": "solid", "render.gpu": False,
                        "panel.world_editor": False, "panel.tools": False,
                        "panel.outliner": False, "panel.properties": False})
app.call("select", objects=["Cut Cube"])
if state()["uv"]["active"]:
    app.call("keys", keys=["tab"])
# Import bakes the glTF transforms into vertex positions. Exercise actual
# viewport model transforms on the parented mesh as well.
app.call("keys", keys=["g", "x", "1", "enter", "r", "z", "3", "0",
                       "enter", "s", "2", "enter"])
s = state()
obj = next(o for o in s["objects"] if o["name"] == "Cut Cube")
assert any(abs(v) > .01 for v in obj["world_origin"]), "fixture needs translation"
app.call("set", values={"camera.target": obj["world_center"],
                        "camera.distance": 5, "camera.yaw": 0,
                        "camera.pitch": 0, "camera.view_half": .6})
if not state()["uv"]["active"]:
    app.call("keys", keys=["tab"])
if state()["uv"]["seam_tool"]:
    app.call("keys", keys=["e"])

for ortho in (False, True):
    app.call("set", values={"camera.ortho": ortho})
    app.call("keys", keys=["e"])
    s = state()
    w, h = s["screen"]
    mouse("move", [w * .49, h * .49])
    hover = state()["uv"]["hover_screen"]
    # Move directly over the snapped vertex, slightly toward the face interior.
    cursor = [p + (c - p) * .01 for p, c in zip(hover, [w / 2, h / 2])]
    mouse("move", cursor)
    hover = state()["uv"]["hover_screen"]
    assert math.dist(hover, cursor) < 8, (hover, cursor)
    check_marker(image_at(f"-{ortho}-hover"), hover)
    mouse("click", cursor)
    anchor = state()["uv"]["anchor_screen"]
    assert math.dist(anchor, hover) < 1
    check_marker(image_at(f"-{ortho}-anchor"), anchor, green=True)
    print("PASS: hover and anchor pixels match the picked vertex; ortho =", ortho, flush=True)
    app.call("keys", keys=["e"])
    if not ortho:
        app.call("keys", keys=["ctrl+="] * 4)

# A second click marks a segment; both unwrap commands retain the marks.
app.call("keys", keys=["e"])
w, h = state()["screen"]
mouse("click", [w * .49, h * .49])
first = state()["uv"]["anchor_screen"]
for u, v in ((.55, .55), (.4, .4), (.6, .4), (.4, .6)):
    mouse("move", [w * u, h * v])
    current = state()["uv"]
    if "hover_screen" in current and math.dist(current["hover_screen"], first) > 10:
        mouse("click", [w * u, h * v])
        break
else:
    raise AssertionError("no second visible vertex")
marks = state()["uv"]["seam_marks"]
assert marks > 0
app.call("keys", keys=["e", "alt+u"])
assert state()["uv"]["islands"] > 0
assert state()["uv"]["seam_marks"] == marks
app.call("keys", keys=["shift+u"])
app.call("wait", frames=30)
assert state()["uv"]["islands"] > 0
assert state()["uv"]["seam_marks"] == marks
print("PASS: manually marked path survives default and xatlas unwrap", flush=True)
