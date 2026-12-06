#!/usr/bin/env python3
"""Exercise the Outliner's view layer columns, filters and colour tags by real
mouse and keyboard input, on an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_outliner_model.py DIR SHOT_PREFIX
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


def wait(frames=6):
    app.call("wait", frames=frames)


def keys(*names):
    app.call("keys", keys=list(names))
    wait()


def objects():
    return {o["name"]: o for o in state()["objects"] if not o["deleted"]}


def rows():
    return [r["name"] for r in state()["workspace"]["outliner_rows"]]


def row(name):
    return next(r for r in state()["workspace"]["outliner_rows"]
                if r["name"] == name)


def controls():
    return state()["workspace"]["controls"]


def press(rect, button="left", mods=""):
    x, y, w, h = rect
    s = state()["ui_scale"]
    action = {"click": [(x + w / 2) * s, (y + h / 2) * s], "button": button}
    if mods:
        action["mods"] = mods
    app.call("mouse", actions=[action])
    wait()


def control(label):
    return next(c for c in controls() if c["label"] == label)


def popup(label):
    return next(c for c in controls() if c["popup"] and c["label"] == label)


def click_row(name, mods=""):
    x, y, w, h = row(name)["rect"]
    press([x + 60.0, y, 60.0, h], mods=mods)
    wait(40)


def filter_switch(label):
    if not any(c["popup"] and c["label"] == label for c in controls()):
        press(control("Filter")["rect"])
    press(popup(label)["rect"])


def close_menu():
    keys("esc")


def column_rect(name, index, count):
    """Column `index` of the `count` shown, from a row's right end."""
    x, y, w, h = row(name)["rect"]
    left = x + 360.0 - 16.0 - count * 28.0
    return [left + index * 28.0 + 8.0, y, 12.0, h]


def drag_onto(name, onto):
    a = row(name)["rect"]
    b = row(onto)["rect"]
    s = state()["ui_scale"]
    x = a[0] + 90.0
    app.call("mouse", actions=[{"drag": [[x * s, (a[1] + a[3] / 2) * s],
                                         [x * s, (b[1] + b[3] / 2) * s]],
                                "button": "left"}])
    wait()


wait(10)
press(control("New Collection")["rect"])
wait(40)
drag_onto("Cube", "Collection")
check(objects()["Cube"]["parent"] >= 0, "a collection holding the cube")

# --- the popover keeps open, and adds columns
press(control("Filter")["rect"])
app.call("screenshot", path=prefix + "filter.png")
for name in ("Exclude from View Layer", "Selectable", "Holdout", "Indirect Only"):
    press(popup(name)["rect"])
    check(popup(name)["current"], name + " column on, the menu still open")
close_menu()
app.call("screenshot", path=prefix + "columns.png")
# Exclude, Selectable, eye, camera, Holdout, Indirect Only.
COUNT = 6

# --- Exclude from View Layer
press(column_rect("Cube", 0, COUNT))
check(not objects()["Cube"]["exclude"], "Exclude is for collections only")
press(column_rect("Collection", 0, COUNT))
check(objects()["Collection"]["exclude"], "the switch excludes the collection")
app.call("screenshot", path=prefix + "excluded.png")
keys("ctrl+z")
check(not objects()["Collection"]["exclude"], "one undo restores it")
keys("ctrl+shift+z")
check(objects()["Collection"]["exclude"], "redo excludes it again")
keys("ctrl+z")

# --- Selectable: bulk selection passes over it
press(column_rect("Cube", 1, COUNT))
check(objects()["Cube"]["hide_select"], "the arrow makes it unselectable")
keys("a")
o = objects()
check(not o["Cube"]["selected"] and o["Light"]["selected"],
      "A selects everything else")
keys("alt+a")
click_row("Cube")
check(objects()["Cube"]["selected"], "a click on its row still selects it")
keys("ctrl+z")
check(not objects()["Cube"]["hide_select"], "one undo restores it")

# --- Holdout and Indirect Only, in Rendered shading's raster view
def centre_shade(name):
    from PIL import Image
    reply = app.call("screenshot", path=prefix + name + ".png")
    image = Image.open(reply["wsl_path"]).convert("RGB")
    return image.getpixel((int(image.width * 0.46), int(image.height * 0.48)))


keys("alt+a")
app.call("set", values={"shading": "Rendered"})
wait(10)
seen = centre_shade("render_plain")
press(column_rect("Cube", 4, COUNT))
check(objects()["Cube"]["holdout"], "the holdout column")
wait(10)
cut = centre_shade("render_holdout")
check(sum(cut) < sum(seen) / 2 and max(cut) < 8,
      "a holdout is black in Rendered: %s from %s" % (cut, seen))
keys("ctrl+z")
press(column_rect("Cube", 5, COUNT))
check(objects()["Cube"]["indirect_only"], "the indirect only column")
wait(10)
gone = centre_shade("render_indirect")
check(gone != seen, "Indirect Only leaves the cube unseen: %s from %s" % (gone, seen))
app.call("screenshot", path=prefix + "flags.png")
keys("ctrl+z")
app.call("set", values={"shading": "Solid"})
wait()
press(column_rect("Cube", 4, COUNT))
press(column_rect("Cube", 5, COUNT))
keys("ctrl+z")
keys("ctrl+z")
o = objects()
check(not o["Cube"]["holdout"] and not o["Cube"]["indirect_only"], "both undo")

# --- filters
filter_switch("Lights")
close_menu()
check("Light" not in rows(), "filtering out lights")
filter_switch("Lights")
close_menu()
check("Light" in rows(), "and back")
click_row("Collection")
press(control("Add")["rect"])
press(popup("UV Sphere")["rect"])
wait()
click_row("UV Sphere")
drag_onto("UV Sphere", "Cube")
check(objects()["UV Sphere"]["parent"] != objects()["Cube"]["parent"],
      "a child under the cube")
check(row("UV Sphere")["depth"] == row("Cube")["depth"] + 1, "drawn under it")
filter_switch("Object Children")
close_menu()
check("UV Sphere" in rows() and "Cube" in rows(), "both rows stay")
check(row("UV Sphere")["depth"] == row("Cube")["depth"],
      "without Object Children it sits beside the cube")
filter_switch("Object Children")
close_menu()
filter_switch("Sort Alphabetically")
close_menu()
press(control("Add")["rect"])
press(popup("Cone")["rect"])
wait()
listed = rows()
check(listed.index("Collection") == 0, "sorted, collections stay first")
inside = [n for n in listed if n in ("Cone", "Cube")]
check(inside == ["Cone", "Cube"], "and objects run by name: %s" % listed)
filter_switch("Sort Alphabetically")
close_menu()

# --- colour tags
click_row("Collection")
x, y, w, h = row("Collection")["rect"]
press([x + 60.0, y, 60.0, h], button="right")
press(popup("Color Tag")["rect"])
app.call("screenshot", path=prefix + "tags.png")
press(popup("Blue")["rect"])
check(objects()["Collection"]["color_tag"] == 5, "a colour tag")
app.call("screenshot", path=prefix + "tagged.png")
keys("ctrl+z")
check(objects()["Collection"]["color_tag"] == 0, "one undo clears it")

# --- deleting an object keeps its children
before = objects()["UV Sphere"]["world_center"]
click_row("Cube")
keys("x")
keys("enter")
o = objects()
check("Cube" not in o and "UV Sphere" in o, "deleting an object keeps its child")
check(all(abs(a - b) < 1e-2 for a, b in zip(o["UV Sphere"]["world_center"], before)),
      "where it was")
keys("ctrl+z")
o = objects()
check("Cube" in o and state()["objects"][o["UV Sphere"]["parent"]]["name"] == "Cube",
      "one undo restores the tree")
x, y, w, h = row("Cube")["rect"]
press([x + 60.0, y, 60.0, h], button="right")
press(popup("Delete Hierarchy")["rect"])
keys("enter")
o = objects()
check("Cube" not in o and "UV Sphere" not in o, "Delete Hierarchy takes the child")
keys("ctrl+z")
check("UV Sphere" in objects(), "and undo restores both")
print("all passed")
