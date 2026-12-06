#!/usr/bin/env python3
"""Exercise the Tool tab's folding Symmetry and Auto-Mask sections by real mouse
input, on an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_tool_sections.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call("state")


def controls():
    return state()["workspace"]["controls"]


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        raise SystemExit(1)


def named(label):
    return next((c for c in controls() if c["label"] == label), None)


def press(c):
    x, y, w, h = c["rect"]
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": "left"}])
    app.call("wait", frames=6)


app.call("wait", frames=10)
press(next(c for c in controls() if c["dropdown"]))
press(next(c for c in controls() if c["popup"] and c["label"] == "Sculpt"))
app.call("wait", frames=20)
if not named("Surface")["active"]:
    press(named("Surface"))
    app.call("wait", frames=20)
symmetry = named("Symmetry")
check(symmetry["shortcut"] == "off", "Symmetry sits folded and says it is off")
check(named("Mirror X") is None, "folded, it hides its options")
press(symmetry)
check(named("Mirror X") is not None, "a click unfolds it")
press(named("Mirror X"))
check(named("Mirror X")["active"], "Mirror X switches on")
check(named("Symmetry")["shortcut"] == "X", "and the title says so")
app.call("screenshot", path=prefix + "symmetry.png")
press(named("Symmetry"))
check(named("Mirror X") is None, "another click folds it")
mask = named("Auto-Mask")
press(mask)
check(named("Cavity") is not None, "Auto-Mask unfolds")
press(named("Cavity"))
check(named("Cavity")["active"], "Cavity switches on")
print("summary:", named("Auto-Mask")["shortcut"] if named("Auto-Mask") else "")
app.call("screenshot", path=prefix + "auto_mask.png")
press(named("Auto-Mask"))
app.call("keys", keys=["d"])
app.call("wait", frames=20)
check(named("Symmetry") is not None, "Voxel Sculpt has Symmetry")
check(named("Auto-Mask") is None, "and no Auto-Mask, which it does not have")
print("all passed")
