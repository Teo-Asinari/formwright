#!/usr/bin/env python3
"""Triple click on an Outliner name selects it all, by real mouse input.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_rename_select.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call("state")


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        raise SystemExit(1)


def name_point(name):
    x, y, w, h = next(r for r in state()["workspace"]["outliner_rows"]
                      if r["name"] == name)["rect"]
    s = state()["ui_scale"]
    return [(x + 90.0) * s, (y + h / 2) * s]


def names():
    return [r["name"] for r in state()["workspace"]["outliner_rows"]]


app.call("wait", frames=10)
at = name_point("Cube")
# Three clicks in one call, so they land within the click time.
click = {"click": at, "button": "left"}
app.call("mouse", actions=[click, click, click])
app.call("wait", frames=4)
app.call("screenshot", path=prefix + "selected.png")
app.call("keys", keys=["del"])
app.call("text", text="Box")
app.call("keys", keys=["enter"])
app.call("wait", frames=4)
check("Box" in names(), "Delete clears the name, typing gives the new one")

at = name_point("Box")
app.call("mouse", actions=[click | {"click": at}] * 3)
app.call("wait", frames=4)
app.call("text", text="Cube")
app.call("keys", keys=["enter"])
app.call("wait", frames=4)
check("Cube" in names() and "BoxCube" not in names(),
      "typing replaces the selected name")

at = name_point("Cube")
app.call("mouse", actions=[click | {"click": at}] * 2)
app.call("wait", frames=4)
app.call("text", text="X")
app.call("keys", keys=["enter"])
app.call("wait", frames=4)
check("CubeX" in names(), "a double click still adds to the name")
print("all passed")
