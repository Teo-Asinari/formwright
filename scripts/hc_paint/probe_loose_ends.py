#!/usr/bin/env python3
"""Paint loose ends: the header shows what a stroke paints and opens the
channel list; the no-channel message points at the switches; Erase on a mask
removes mask touch-ups; Clone copies only the armed channels."""
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from common import app, click, control, controls, enter_paint, export, keys, \
    state, stroke, channel_map
from formwright_agent import in_wsl, to_windows  # noqa: E402

low = enter_paint()


def badge():
    found = [c for c in controls() if c["label"].startswith("Paints ")]
    assert found, sorted({c["label"] for c in controls()})
    return found[0]


# --- header badge ---------------------------------------------------------
assert badge()["label"] == "Paints B", badge()
click("Tool")
click("Arm Roughness")
assert badge()["label"] == "Paints B R", badge()
click("None")
assert badge()["label"] == "Paints nothing", badge()
click("Layers")
click(badge()["label"])
assert state()["workspace"]["tab"] == 1, "badge did not open the Tool tab"

# --- the no-channel message ----------------------------------------------
stroke()
assert any("Properties > Tool" in m for m in state()["messages"][-3:]), \
    state()["messages"][-3:]
click("All")
click("None")
click("Arm Base Color")


def red(files):
    base = [v for k, v in files.items() if "base" in k.lower()][0][..., :3]
    return int((np.abs(base * 255 - [196, 68, 62]) <= 3).all(axis=2).sum())


# --- Erase on a mask -----------------------------------------------------
keys("ctrl+n")
stroke()
shown = red(export(low))
assert shown > 300, shown
keys("ctrl+m")  # a mask, painting black: hide
stroke()
hidden = red(export(low))
assert hidden < 0.2 * shown, ("mask did not hide", hidden, shown)
click("Erase")
stroke()
back = red(export(low))
assert back > 0.8 * shown, ("erase on the mask did not reveal", back, shown)
keys("ctrl+m", "ctrl+m")  # white, then back to the layer's channels

# --- Clone copies only the armed channels ---------------------------------
# With the side panels away the painted object is in the clear, mid-view.
keys("ctrl+n")
click("Clone")
app.call("set", values={"panel.outliner": False, "panel.tools": False,
                        "panel.properties": False,
                        "paint.color": [0.1, 0.8, 0.2]})
app.call("wait", frames=3)


def base(files):
    return [v for k, v in files.items() if "base" in k.lower()][0][..., :3]


def changed(a, b):
    return int((np.abs(base(a) - base(b)) > 0.02).any(axis=-1).sum())


keys("b", "b", "b")  # the B cycle: Clone, Fill, Erase, then Paint
app.call("mouse", actions=[{"drag": [[760, 500], [840, 500]], "steps": 16}])
app.call("wait", frames=3)
keys("b", "b", "b", "b")  # Paint -> Clone
app.call("mouse", actions=[{"click": [800, 500], "mods": "alt"}])
app.call("wait", frames=3)
assert state()["messages"][-1] == "Clone source set", state()["messages"][-1]
before = export(low)
assert changed(before, before) == 0
clone_drag = [{"drag": [[800, 300], [800, 360]], "steps": 16}]
keys("shift+1", "shift+2")  # roughness only
app.call("mouse", actions=clone_drag)
app.call("wait", frames=3)
unarmed = export(low)
assert changed(before, unarmed) == 0, ("clone wrote unarmed base colour",
                                       changed(before, unarmed))
keys("shift+1")  # base colour too
app.call("mouse", actions=clone_drag)
app.call("wait", frames=3)
armed = export(low)
assert changed(unarmed, armed) > 300, ("clone copied nothing",
                                       changed(unarmed, armed))
print("PASS: header badge opens the channel list; message points at the "
      "switches; Erase on a mask reveals; Clone copies only armed channels")
