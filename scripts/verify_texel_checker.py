#!/usr/bin/env python3
"""The Texel Density checker on the model, and a movable, resizable UV panel.

Texel Density and Islands + Density lay a checker through the mesh's UVs
over the model (tinted by density deviation or by island), and Checker /UV
sets its scale. The UV panel moves by its title bar and resizes from its
bottom-right grip.

Usage: verify_texel_checker.py AGENT_DIR FIXTURE_DIR ASSET [SHOT_PREFIX]
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/ASSET.obj.
Requires Pillow.
"""
import sys
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[4] if len(sys.argv) > 4 else "/tmp/formwright-texel-checker"


def state():
    return app.call("state", timeout=120)


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)
    return Image.open(path).convert("L")


def checker_steps(image):
    """In the middle of the view, where the model sits: how often a row
    steps between light and dark squares. Light and dark are relative to
    the surface's own median, so any theme's island hues work; a plain
    tint barely steps at all, and the wireframe is too thin to count."""
    w, h = image.size
    crop = image.crop((int(w * .4), int(h * .3), int(w * .6), int(h * .7)))
    cw, ch = crop.size
    px = crop.load()
    surface = sorted(v for v in crop.getdata() if v > 30)
    median = surface[len(surface) // 2]
    steps = 0
    for y in range(ch):
        last = 0
        for x in range(cw):
            v = px[x, y]
            k = 2 if v > median * 1.3 else 1 if 30 < v < median * .77 else 0
            if k and last and k != last:
                steps += 1
            if k:
                last = k
    return steps


def model(label):
    while state()["uv"]["atlas"] != "off":
        app.call("keys", keys=["i"])
    return checker_steps(shot(label))


mesh = next(o["name"] for o in state()["objects"] if o["draws"] > 0)
app.call("select", objects=[mesh])
app.call("set", values={"shading": "solid", "panel.world_editor": False,
                        "panel.properties": False, "panel.tools": False,
                        "panel.outliner": False})
app.call("keys", keys=["kp_period"])
if not state()["uv"]["active"]:
    app.call("keys", keys=["tab"])
app.call("keys", keys=["alt+u"], timeout=300)
app.call("wait", frames=10)
assert state()["uv"]["islands"] > 0, "Smart UV Project made no islands"

# The model, with the atlas out of the way (choosing a display docks it).
app.call("set", values={"uv.visualization": "islands"})
plain = model("islands")
app.call("set", values={"uv.visualization": "density"})
assert state()["uv"]["visualization"] == "density"
checker = model("density")
print("checker steps: islands", plain, "density", checker)
assert checker > max(10 * plain, 200), ("no checker on the model", plain,
                                        checker)
app.call("set", values={"uv.visualization": "islands_density"})
combined = model("islands-density")
print("checker steps: islands + density", combined)
assert combined > max(10 * plain, 200), ("no checker in Islands + Density",
                                         plain, combined)
app.call("set", values={"uv.checker_squares": 8})
assert state()["uv"]["checker_squares"] == 8
coarse = model("coarse")
print("steps at 32 and 8 squares per UV:", combined, coarse)
assert coarse < combined * .6, ("Checker /UV did not coarsen", combined,
                                coarse)

# The UV panel: move it by its title bar, resize it by its grip.
while state()["uv"]["atlas"] != "docked":
    app.call("keys", keys=["i"])
app.call("wait", frames=3)
s = state()
scale = s["ui_scale"]
x, y, w, h = s["uv"]["panel"]
side = s["uv"]["rect"][2]
title = [(x + w / 2) * scale, (y + 12) * scale]
dropped = [title[0] + 300 * scale, title[1] + 60 * scale]
app.call("mouse", actions=[{"down": title}, {"move": [title[0] + 150 * scale,
                                                     title[1] + 30 * scale]},
                           {"move": dropped}, {"up": dropped}])
app.call("wait", frames=3)
moved = state()["uv"]
assert moved["floating"], moved
assert abs(moved["panel"][0] - (x + 300)) < 2 and \
    abs(moved["panel"][1] - (y + 60)) < 2, (x, y, moved["panel"])
x, y, w, h = moved["panel"]
grip = [(x + w - 5) * scale, (y + h - 5) * scale]
pulled = [grip[0] - 120 * scale, grip[1] - 120 * scale]
app.call("mouse", actions=[{"down": grip}, {"move": pulled},
                           {"up": pulled}])
app.call("wait", frames=3)
resized = state()["uv"]
assert abs(resized["rect"][2] - (side - 120)) < 2, (side, resized["rect"])
assert abs(resized["panel"][0] - x) < 2, "resizing moved the panel"
shot("atlas-moved")
print("PASS: texel checker on the model in Texel Density and Islands + "
      "Density, Checker /UV scales it; the UV panel moves and resizes")
