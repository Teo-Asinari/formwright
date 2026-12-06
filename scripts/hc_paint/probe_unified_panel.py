#!/usr/bin/env python3
"""One panel for painting (Impasto's sidebar): the Layers tab shows the
stack with each layer's channels, lets channels be added to a layer after
it is made, and arms or disarms what a stroke paints -- no trip to the
Tool tab."""
from common import app, click, control, controls, enter_paint, keys, state, \
    stroke

enter_paint()
assert state()["workspace"]["tab"] == 7
keys("ctrl+n")
layer = state()["layers"][-1]
assert layer["channels"] == "", layer

# Brush channels are armed from the Layers tab itself.
for name in ("Base Color", "Roughness", "Metallic", "Normal", "Height",
             "Emissive", "Subsurface"):
    control("Arm " + name)
control("All")
control("None")


def armed():
    return [c["name"] for c in state()["paint_channels"] if c["armed"]]


click("Arm Metallic")
assert "Metallic" in armed(), armed()
click("Arm Metallic")
assert "Metallic" not in armed(), armed()

# Add a channel to the layer after it was made: it holds it, empty, and the
# brush paints it.
click("Add Roughness")
layer = state()["layers"][-1]
assert layer["channels"] == "R", layer
assert "Roughness" in armed(), armed()
# Its row in the layer's channels, and its letter gone from Add.
control("Roughness %")
assert not [c for c in controls() if c["label"] == "Add Roughness"]
keys("ctrl+z")
assert state()["layers"][-1]["channels"] == "", "undo did not take it back"
keys("ctrl+shift+z")
assert state()["layers"][-1]["channels"] == "R"

# Painting from here writes the armed channels into the selected layer.
stroke()
assert state()["layers"][-1]["channels"] == "BR", state()["layers"][-1]
# The edited channel's value and the brush are on the same tab.
control("Radius")
control("Hardness")
assert any(c["label"].startswith("Color") for c in controls())
print("PASS: one panel -- stack with channel letters, Add channel after "
      "creation (undoable), brush channels armed in place, value and brush")
