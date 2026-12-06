#!/usr/bin/env python3
"""A collection instance's light shines in Rendered shading, with its source
collection excluded, by real input on an isolated running Formwright.

    verify_outliner_instance_light.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2]
app.call("wait", frames=10)


def state():
    return app.call("state")


def press(rect):
    x, y, w, h = rect
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": "left"}])
    app.call("wait", frames=8)


def control(label, popup=False):
    return next(c for c in state()["workspace"]["controls"]
                if c["label"] == label and (c["popup"] or not popup))["rect"]


def row(name):
    return next(r for r in state()["workspace"]["outliner_rows"]
                if r["name"] == name)["rect"]


def lit(name):
    reply = app.call("screenshot", path=prefix + name + ".png")
    image = Image.open(reply["wsl_path"]).convert("RGB")
    return sum(image.getpixel((int(image.width * 0.5) + 20,
                               int(image.height * 0.44))))


press(control("New Collection"))
app.call("wait", frames=40)
a, b = row("Light"), row("Collection")
s = state()["ui_scale"]
x = a[0] + 110.0
app.call("mouse", actions=[{"drag": [[x * s, (a[1] + a[3] / 2) * s],
                                     [x * s, (b[1] + b[3] / 2) * s]],
                            "button": "left"}])
app.call("wait", frames=8)
app.call("set", values={"shading": "rendered"})
app.call("wait", frames=10)
with_light = lit("light_source")
press(control("Filter"))
press(control("Exclude from View Layer", True))
app.call("keys", keys=["esc"])
app.call("wait", frames=6)
# Exclude, eye, camera: three columns.
b = row("Collection")
press([b[0] + 360.0 - 16.0 - 84.0 + 8.0, b[1], 12.0, b[3]])
app.call("wait", frames=10)
without = lit("light_excluded")
assert without < with_light - 30, (with_light, without)
press(control("Add"))
press(control("Collection Instance", True))
press(control("Collection", True))
app.call("wait", frames=10)
again = lit("light_instanced")
print("lit %d, excluded %d, instanced %d" % (with_light, without, again))
assert again > without + 30, (without, again)
print("all passed")
