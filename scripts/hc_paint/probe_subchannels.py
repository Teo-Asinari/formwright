#!/usr/bin/env python3
"""Emission and subsurface subchannels: Emission strength, Subsurface radius
and Subsurface scale are paintable channels of their own; a layer row counts
each group's channels as Impasto does ("E(2)", "SS(3)"); Add puts one on a
layer after it was made; a stroke writes just the armed ones."""
from common import app, channel_map, click, control, controls, \
    enter_paint, export, \
    keys, state, stroke

low = enter_paint()


def top():
    return state()["layers"][-1]


click("Tool")
# Hidden until their group is in use.
assert not [c for c in controls() if c["label"] == "Arm Subsurface Scale"]
click("Arm Subsurface")
control("Arm Subsurface Radius")
control("Arm Subsurface Scale")
click("Arm Subsurface")
click("Arm Base Color")
click("Arm Emissive")

# Emission strength alone: the layer holds one emission channel.
keys("ctrl+n")
click("Arm Emission Strength")
click("Arm Emissive")
app.call("set", values={"paint.channel": "Emission Strength"})
app.call("set", values={"paint.value": 0.6})
stroke()
assert top()["channels"] == "E(1)", top()
files = export(low)
strength = channel_map(files, "emission_strength")
assert strength.max() > 0.5, strength.max()

# Emissive colour too: E(2).
click("Arm Emissive")
stroke()
assert top()["channels"] == "E(2)", top()

# A new layer, its subsurface channels added after the fact.
keys("ctrl+n")
click("Layers")
assert not [c for c in controls() if c["label"] == "Add Subsurface Radius"]
click("Add Subsurface")
click("Add Subsurface Radius")
assert top()["channels"] == "SS(2)", top()
click("Add Subsurface Scale")
assert top()["channels"] == "SS(3)", top()
click("Tool")
click("None")
click("Arm Base Color")
click("Arm Subsurface")
click("Arm Subsurface Scale")
click("Arm Subsurface")
stroke()
assert top()["channels"] == "B SS(3)", top()
print("PASS: emission and subsurface subchannels paint, count as E(n) and "
      "SS(n), and are added to a layer after it was made")
