#!/usr/bin/env python3
"""Check rendered UV diagnostics in an isolated UV Density Fixture session.

Generate the fixture with dcc_uv_metrics_tests OUTPUT.andmesh, then open it
in a hidden viewport with its own agent directory. Requires Pillow.
Usage: verify_uv_visualization.py AGENT_DIR [SCREENSHOT_PREFIX]
"""
import math
import sys
from pathlib import Path

from PIL import Image

from formwright_agent import Formwright

app = Formwright(sys.argv[1])
prefix = sys.argv[2] if len(sys.argv) > 2 else "/tmp/formwright-uv-display"


def state():
    return app.call("state")


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)
    return Image.open(path).convert("RGB")


def atlas_point(uv, snapshot):
    x, y, side, _ = snapshot["uv"]["rect"]
    scale = snapshot["ui_scale"]
    return ((x + uv[0] * side) * scale,
            (y + (1 - uv[1]) * side) * scale)


def pixels_near(image, point, radius=3):
    x, y = map(round, point)
    return [image.getpixel((i, j))
            for j in range(y - radius, y + radius + 1)
            for i in range(x - radius, x + radius + 1)]


def samples(image, snapshot):
    return [image.getpixel(tuple(map(round, atlas_point(uv, snapshot))))
            for uv in ((.45, .25), (.25, .35), (2.65 / 3, .35 / 3))]


def mode(name):
    app.call("set", values={"uv.visualization": name})
    image = shot(name)
    snapshot = state()
    return image, snapshot, samples(image, snapshot)


app.call("select", objects=["UV Density Fixture"])
app.call("set", values={"shading": "solid", "camera.yaw": 0,
                        "camera.pitch": 0, "panel.world_editor": False,
                        "panel.properties": False, "panel.tools": True,
                        "uv.density_target": 0})
if not state()["uv"]["active"]:
    app.call("keys", keys=["tab"])
app.call("keys", keys=["alt+a"])

image, before, colors = mode("islands")
# Existing user themes may choose any hue family. Compare chart identity,
# allowing the transparent Islands fill to show some background variation.
same_chart = math.dist(colors[0], colors[1])
other_chart = math.dist(colors[0], colors[2])
assert same_chart < other_chart * .75, colors
assert math.dist(colors[0], colors[2]) > 25, colors
corner = atlas_point((.05, .05), before)
assert sum(max(p) < 25 for p in pixels_near(image, corner)) >= 5
# The internal triangle edge must be black as well as the island border.
edge = atlas_point((.35, .35), before)
assert any(max(p) < 25 for p in pixels_near(image, edge, 1))

image, density, colors = mode("density")
# Blue below the reference density, white at it, red above: red minus blue
# rises with density.
warmth = [r - b for r, g, b in colors]
print("density warmth", warmth)
assert warmth[0] > warmth[1] + 15 > warmth[2] + 30, warmth
assert density["uv"]["invalid_triangles"] == 0
mapping = density["uv"]["mapping_hash"]
geometry = density["uv"]["geometry_hash"]
rebuilds = density["uv"]["diagnostic_rebuilds"]
app.call("wait", frames=20)
assert state()["uv"]["diagnostic_rebuilds"] == rebuilds
target = density["uv"]["average_density"] * 2
app.call("set", values={"uv.density_target": target})
fixed = samples(shot("fixed-target"), state())[0]
assert fixed[0] - fixed[2] < warmth[0] - 30, (fixed, warmth)
assert state()["uv"]["diagnostic_rebuilds"] == rebuilds
app.call("set", values={"uv.density_target": 0})

image, stretch, colors = mode("stretch")
values = list(map(max, colors))
assert abs(values[0] - values[2]) < 3 and values[1] < values[0] - 35, values
assert stretch["uv"]["mapping_hash"] == mapping
assert stretch["uv"]["geometry_hash"] == geometry

image, density, colors = mode("density")
point = atlas_point((.45, .25), density)
app.call("mouse", actions=[{"click": point, "button": "left"}])
selected_image = shot("selected")
selected = state()
assert selected["uv"]["selection_count"] == 1
assert math.dist(samples(selected_image, selected)[0], colors[0]) < 3
selected_corner = atlas_point((.05, .05), selected)
assert any(g > 140 and b > 180 and r < 100
           for r, g, b in pixels_near(selected_image, selected_corner))

app.call("keys", keys=["s", "2", "enter"])
scaled = state()
assert scaled["uv"]["max_density"] > density["uv"]["max_density"] * 1.99
assert scaled["uv"]["diagnostic_rebuilds"] > rebuilds
app.call("keys", keys=["ctrl+z"])
restored = state()
assert restored["uv"]["mapping_hash"] == mapping
assert abs(restored["uv"]["max_density"] - density["uv"]["max_density"]) < .1

# World scaling must update the measurement without changing UVs.
app.call("keys", keys=["tab", "s", "2", "enter", "tab"])
world_scaled = state()
assert abs(world_scaled["uv"]["average_density"] * 2 -
           density["uv"]["average_density"]) < .1
assert abs(world_scaled["uv"]["max_stretch"] -
           density["uv"]["max_stretch"]) < .001
assert world_scaled["uv"]["mapping_hash"] == mapping
app.call("keys", keys=["tab", "ctrl+z", "tab", "alt+a"])

# Stretch fills the model plainly; the density views lay a checker on it
# (verify_texel_checker.py), so colours compare under Stretch.
image, stretch, colors = mode("stretch")
# Hide the panels as well: saved panel widths can otherwise cover a fixture.
app.call("set", values={"panel.tools": False, "panel.outliner": False})
# Inspect the same black topology and colored faces in 3D.
while state()["uv"]["atlas"] != "off":
    app.call("keys", keys=["i"])
image = shot("model")
# Match the diagnostic colors measured in this session instead of assuming
# the default palette. The 3D fill is 92% opaque over the mesh material.
region = image.crop((int(image.width * .42), int(image.height * .15),
                     int(image.width * .75), int(image.height * .85)))
for tint in (colors[0], colors[2]):
    count = sum(math.dist(p, tint) < 25 for p in region.getdata())
    assert count > 100, (tint, count)
print("PASS: island hues, density/stretch, black topology, cyan selection, "
      "target reference, caching, UV undo, world scale, and model shading")
