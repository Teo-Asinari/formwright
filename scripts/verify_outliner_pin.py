#!/usr/bin/env python3
"""Pinned Outliner filters outlast a session. First run with `set`, quit, launch
again with the same settings folder and run with `check`.

    verify_outliner_pin.py DIR SHOT_PREFIX set|check
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
step = sys.argv[3] if len(sys.argv) > 3 else "set"
app.call("wait", frames=10)


def controls():
    return app.call("state")["workspace"]["controls"]


def press(c):
    x, y, w, h = c["rect"]
    s = app.call("state")["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": "left"}])
    app.call("wait", frames=6)


press(next(c for c in controls() if c["label"] == "Filter"))
menu = {c["label"]: c for c in controls() if c["popup"]}
if step == "set":
    assert menu["Holdout"]["current"] is False
    press(menu["Holdout"])
    press({c["label"]: c for c in controls() if c["popup"]}["Pin These Filters"])
    assert {c["label"]: c for c in controls() if c["popup"]}["Pin These Filters"]["current"]
    print("set")
    app.call("quit", force=True)
else:
    assert menu["Holdout"]["current"] is True, "the column came back"
    assert menu["Pin These Filters"]["current"] is True, "and still pinned"
    print("all passed")
