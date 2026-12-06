#!/usr/bin/env python3
"""Add and delete collections by real input, as Blender's Outliner has them, on
an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_collections.py DIR SHOT_PREFIX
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


def names():
    return [r["name"] for r in state()["workspace"]["outliner_rows"]]


def press(rect, button="left"):
    x, y, w, h = rect
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": button}])
    app.call("wait", frames=6)


def control(label):
    return next(c for c in state()["workspace"]["controls"]
                if c["label"] == label)


def row_rect(name):
    x, y, w, h = next(r for r in state()["workspace"]["outliner_rows"]
                      if r["name"] == name)["rect"]
    return [x + 60.0, y, 120.0, h]


def select(name):
    press(row_rect(name))
    # Not a double click on the next one.
    app.call("wait", frames=40)


def drag_into(name, into):
    a, b = row_rect(name), row_rect(into)
    s = state()["ui_scale"]
    x = a[0] + 60.0
    app.call("mouse", actions=[{"drag": [[x * s, (a[1] + a[3] / 2) * s],
                                         [x * s, (b[1] + b[3] / 2) * s]],
                                "button": "left"}])
    app.call("wait", frames=6)


def depth_order():
    return names()


app.call("wait", frames=10)
start = names()
press(control("New Collection")["rect"])
check("Collection" in names(), "the button adds a collection")
app.call("screenshot", path=prefix + "added.png")
app.call("wait", frames=40)
press(control("New Collection")["rect"])
check("Collection 2" in names(), "a second is named apart")
check(names().index("Collection 2") == names().index("Collection") + 1,
      "and goes inside the selected one")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=6)
check("Collection 2" not in names(), "undo takes it away")

drag_into("Cube", "Collection")
before = names()
select("Collection")
app.call("keys", keys=["x"])
app.call("wait", frames=4)
app.call("keys", keys=["enter"])
app.call("wait", frames=6)
check("Collection" not in names() and "Cube" in names(),
      "Delete removes the collection and keeps what it held")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=6)
check(names() == before, "one undo brings it back, with Cube inside")
app.call("keys", keys=["ctrl+shift+z"])
app.call("wait", frames=6)
check("Collection" not in names() and "Cube" in names(), "redo deletes it again")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=6)

select("Collection")
press(row_rect("Collection"), "right")
app.call("screenshot", path=prefix + "menu.png")
press(next(c for c in state()["workspace"]["controls"]
           if c["popup"] and c["label"] == "Delete Hierarchy")["rect"])
app.call("keys", keys=["enter"])
app.call("wait", frames=6)
check("Collection" not in names() and "Cube" not in names(),
      "Delete Hierarchy takes everything in it")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=6)
check(names() == before, "and undo restores it all")
print("all passed")
