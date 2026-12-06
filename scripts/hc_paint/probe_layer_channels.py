#!/usr/bin/env python3
"""Step 2: each layer row says which channels the layer holds (B R M N H E
S), as Impasto's layer list does; opacity and blend appear only when they
are not the defaults."""
from common import app, click, control, enter_paint, keys, state, stroke

enter_paint()


def layers():
    return state()["layers"]


def row(name):
    return control(name)


click("Layers")

keys("ctrl+n")
new = layers()[-1]
assert new["channels"] == "", new
assert row(new["name"])["shortcut"] == "", row(new["name"])

# Arm Roughness alone and paint: the new layer now holds R, nothing else.
click("Tool")
click("None")
click("Arm Roughness")
stroke()
new = layers()[-1]
assert new["channels"] == "R", new
click("Layers")
assert row(new["name"])["shortcut"] == "R", row(new["name"])

# Add Metallic: R M, in channel order.
click("Tool")
click("Arm Metallic")
stroke()
assert layers()[-1]["channels"] == "RM", layers()[-1]
click("Layers")
assert row(new["name"])["shortcut"] == "R M", row(new["name"])

# Non-default opacity shows; default blend does not.
click("Opacity %")
app.call("text", text="40")
keys("enter")
app.call("wait", frames=2)
assert row(new["name"])["shortcut"] == "R M  40%", row(new["name"])
print("PASS: layer rows show the channels each layer holds, and opacity or "
      "blend only when changed")
