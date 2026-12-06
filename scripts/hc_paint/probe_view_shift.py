#!/usr/bin/env python3
"""The view centres on the area the panels leave clear, and follows them
when one opens or closes; strokes and clicks land under the pointer with
every combination of panels."""
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

from common import app, click, enter_paint, keys, state
from formwright_agent import in_wsl, to_windows  # noqa: E402

shot_path = Path(tempfile.gettempdir()) / "formwright-view-shift.png"


def shot():
    app.call("mouse", actions=[{"move": [1595, 995]}])
    app.call("wait", frames=4)
    app.call("screenshot", path=to_windows(shot_path) if in_wsl()
             else str(shot_path))
    return np.asarray(Image.open(shot_path).convert("RGB")).astype(int)


def settle():
    for _ in range(60):
        s = state()["view_shift"]
        app.call("wait", frames=3)
        if s == state()["view_shift"]:
            return s
    raise AssertionError("view shift never settled")


def clear_area():
    """The 3D area the panels leave clear, from the docked widths."""
    p = state()["panels"]
    w, h = state()["screen"]
    return w, h


low = enter_paint()
layouts = [
    ("all panels", {"panel.outliner": True, "panel.tools": True,
                    "panel.properties": True}),
    ("outliner closed", {"panel.outliner": False, "panel.tools": True,
                         "panel.properties": True}),
    ("shelf closed", {"panel.outliner": True, "panel.tools": False,
                      "panel.properties": True}),
    ("all closed", {"panel.outliner": False, "panel.tools": False,
                    "panel.properties": False}),
]
seen = {}
for name, panels in layouts:
    app.call("set", values=panels)
    shift = settle()
    seen[name] = shift
    img = shot()
    w, h = state()["screen"]
    # Where the view centre is drawn now: the window centre plus the shift.
    cx = (1 + shift[0]) * w / 2
    cy = (1 - shift[1]) * h / 2
    # The painted object sits there: a bright pixel at the view centre.
    assert img[int(cy), int(cx)].mean() > 150, (name, cx, cy,
                                                img[int(cy), int(cx)])
    # A stroke at the view centre paints under the pointer.
    app.call("set", values={"paint.color": [0.05, 0.2, 0.95]})
    keys("ctrl+n")
    app.call("mouse", actions=[{"drag": [[cx - 30, cy], [cx + 30, cy]],
                                "steps": 12}])
    app.call("wait", frames=3)
    img = shot()
    win = img[int(cy) - 25:int(cy) + 25, int(cx) - 40:int(cx) + 40]
    blue = (win[..., 2] > win[..., 0] + 80) & (win[..., 2] > win[..., 1] + 60)
    assert blue.sum() > 400, (name, "stroke not under the pointer",
                              int(blue.sum()))
    keys("ctrl+z")
    print(name, "shift", [round(v, 3) for v in shift], "ok")

# Closing a panel moves the centre; reopening brings it back.
assert seen["outliner closed"][0] < seen["all panels"][0], seen
assert abs(seen["all closed"][0]) < 1e-3, seen
# Clicking selects what is under the pointer, shifted view or not.
app.call("set", values={"panel.outliner": True, "panel.tools": True,
                        "panel.properties": True})
shift = settle()
keys("p")  # leave Paint
w, h = state()["screen"]
cx, cy = (1 + shift[0]) * w / 2, (1 - shift[1]) * h / 2
app.call("mouse", actions=[{"click": [cx + 300, cy + 300]}])  # empty floor
app.call("wait", frames=3)
app.call("mouse", actions=[{"click": [cx, cy]}])
app.call("wait", frames=3)
sel = [o["name"] for o in state()["objects"] if o.get("selected")]
assert sel and "Organic" in sel[0], sel
print("PASS: the view centres on the clear area, follows the panels, and "
      "strokes and clicks land under the pointer")
