#!/usr/bin/env python3
"""Step 1: the armed paint channels are visible in Properties > Tool and
switch in one click; one stroke writes every armed channel and none other;
with none armed a warning says so and a stroke changes nothing."""
import numpy as np

from common import app, click, control, controls, enter_paint, export, keys, \
    state, stroke, channel_map

low = enter_paint()
click("Tool")
names = ["Base Color", "Roughness", "Metallic", "Normal", "Height",
         "Emissive", "Subsurface"]


def armed():
    return [c["name"] for c in state()["paint_channels"] if c["armed"]]


# Every channel is listed, with its own arm switch, and All / None.
for n in names:
    control(n)
    control("Arm " + n)
# Subchannels wait under their groups until one is armed.
assert not [c for c in controls() if c["label"] == "Arm Emission Strength"]
click("Arm Emissive")
control("Arm Emission Strength")
click("Arm Emissive")
control("All")
control("None")
assert armed() == ["Base Color"], armed()

click("Arm Roughness")
click("Arm Metallic")
assert armed() == ["Base Color", "Roughness", "Metallic"], armed()
# The switch says what it shows.
assert control("Arm Roughness")["active"], control("Arm Roughness")

# Distinct values, so the export shows which channels the stroke wrote.
click("Roughness")
assert [c["name"] for c in state()["paint_channels"] if c["selected"]] == \
    ["Roughness"]
app.call("set", values={"paint.value": 0.1})
click("Metallic")
app.call("set", values={"paint.value": 0.9})
click("Base Color")

keys("ctrl+n")
stroke()
after = export(low)
base = [v for k, v in after.items() if "base" in k.lower()]
assert base, sorted(after)
base = base[0][..., :3]
# The default brush colour, sRGB (196, 68, 62).
red = (np.abs(base * 255 - [196, 68, 62]) <= 3).all(axis=2)
assert red.sum() > 300, ("base colour not painted", red.sum())
rough = channel_map(after, "rough")
assert (np.abs(rough - 0.1) < 0.03).sum() > 300, "roughness not painted 0.1"
metal = channel_map(after, "metal")
assert (np.abs(metal - 0.9) < 0.03).sum() > 300, "metallic not painted 0.9"
# Unarmed channels: not written, so not exported or left flat.
for word in ("height", "emiss", "subsurf"):
    flat = [v for k, v in after.items() if word in k.lower()]
    assert not flat or float(np.ptp(flat[0])) < 0.02, (word, "unarmed painted")

# None: nothing armed, a warning in the tab, and a stroke writes nothing.
click("None")
assert armed() == [], armed()
warning = [c for c in controls() if c["label"].startswith("Nothing armed")]
assert warning, "no warning with nothing armed"
again = export(low)
stroke()
last = export(low)
for word in ("base", "rough", "metal"):
    a, b = channel_map(again, word), channel_map(last, word)
    assert int((np.abs(a - b) > 0.02).sum()) == 0, (word, "painted unarmed")
click("All")
# All arms the subchannels too, which then show under their groups.
assert len(armed()) == len(names) + 3, armed()
for n in ("Emission Strength", "Subsurface Radius", "Subsurface Scale"):
    control("Arm " + n)
print("PASS: armed channels listed with switches, All/None, warning; one "
      "stroke writes exactly the armed channels")
