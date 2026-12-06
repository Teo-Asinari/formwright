#!/usr/bin/env python3
"""Exercise the Outliner's display modes, orphan purge and the second Outliner
by real mouse and keyboard input, on an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_outliner_modes.py DIR SHOT_PREFIX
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


def controls():
    return state()["workspace"]["controls"]


def has(label):
    return any(c["label"] == label for c in controls())


def control(label, nth=0):
    return [c for c in controls() if c["label"] == label][nth]


def starts(prefix_text):
    return next(c for c in controls() if c["label"].startswith(prefix_text))


def press(c, button="left"):
    x, y, w, h = c["rect"]
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s],
                                "button": button}])
    wait()


def objects():
    return {o["name"]: o for o in state()["objects"] if not o["deleted"]}


def choose_mode(current, name):
    press(control(current))
    press(next(c for c in controls() if c["popup"] and c["label"] == name))


def shot(name):
    app.call("screenshot", path=prefix + name + ".png")


wait(10)
# A material for the Cube, for the rows below to list.
click_cube = next(r for r in state()["workspace"]["outliner_rows"]
                  if r["name"] == "Cube")["rect"]
press({"rect": [click_cube[0] + 110.0, click_cube[1], 40.0, click_cube[3]]})
press(control("Material"))
press(control("New"))

# --- Blender File
choose_mode("View Layer", "Blender File")
check(any(c["label"] == "Blender File" for c in controls()), "the mode changes")
for name in ("Cameras", "Collections", "Empties", "Lights", "Materials", "Meshes",
             "Textures"):
    check(has(name), name + " folder")
check(control("Meshes")["shortcut"] == "1", "with a count")
press(control("Fold Meshes"))
check(has("Cube"), "a folder opens to what it holds")
shot("file")
press(control("Fold Lights"))
press(control("Light"))
check(objects()["Light"]["selected"], "a row selects its object")
press(control("Cube"))
check(objects()["Cube"]["selected"], "and another")
press(control("Fold Materials"))
material = next(c for c in controls() if c["shortcut"].endswith("users"))
press(control("Object"))
press(material)
check(state()["workspace"]["tab"] == 2, "a material row opens the Material tab")
press(control("Object"))

# --- Scenes
choose_mode("Blender File", "Scenes")
check(has("Scene"), "the scene")
press(control("Fold Scene"))
check(has("World") and has("View Layer", ) and has("Objects"), "its parts")
shot("scenes")
press(control("World"))
check(state()["workspace"]["tab"] == 3, "World opens the World tab")
press(control("Object"))

# --- Data API
choose_mode("Scenes", "Data API")
check(has("camera"), "properties by group")
press(control("Fold camera"))
shot("data_api")
ortho = next(c for c in controls() if c["label"].startswith("ortho"))
before = app.call("get", names=["camera.ortho"])["camera.ortho"]
press(ortho)
after = app.call("get", names=["camera.ortho"])["camera.ortho"]
check(after != before, "a value edits from its row")
press(next(c for c in controls() if c["label"].startswith("ortho")))

# --- Orphan Data: make a material nothing uses, purge it, undo
choose_mode("Data API", "Orphan Data")
start = starts("Purge")
check(start["label"] == "Purge 0 unused" and not start["enabled"],
      "with nothing unused, the button is off")
press(control("Material"))
# A copy takes the slot, and leaves the first unused.
press(control("Copy"))
wait()
rows_now = starts("Purge")
print("after new:", rows_now["label"])
shot("orphans")
count = int(rows_now["label"].split()[1])
check(count > 0, "something unused to purge")
press(rows_now)
check(starts("Purge")["label"].split()[1] == "0", "purged, nothing is listed")
keys("ctrl+z")
check(int(starts("Purge")["label"].split()[1]) == count, "one undo brings it back")
keys("ctrl+shift+z")
check(starts("Purge")["label"].split()[1] == "0", "redo purges again")
keys("ctrl+z")
check(int(starts("Purge")["label"].split()[1]) == count, "undo again")

# --- a second Outliner, showing something else
choose_mode("Orphan Data", "View Layer")
press(control("View Layer"))
press(next(c for c in controls() if c["popup"] and c["label"] == "Second Outliner"))
check(has("2: View Layer"), "a second Outliner opens")
# Its rows stand until something changes: no walk of the scene per frame.
wait(5)
built = state()["workspace"]["pane_rebuilds"]
wait(60)
check(state()["workspace"]["pane_rebuilds"] == built,
      "sixty frames rebuild nothing")
press(control("Add"))
press(next(c for c in controls() if c["popup"] and c["label"] == "Cone"))
check(state()["workspace"]["pane_rebuilds"] > built and has("Cone"),
      "an edit rebuilds, and the row is there")
keys("ctrl+z")
check(not has("Cone"), "and undo takes the row away")
check(has("Cube") and has("Light"), "with a tree of its own")
shot("second")
press(control("Cube"))
check(objects()["Cube"]["selected"], "a click in it selects")
rows = state()["workspace"]["outliner_rows"]
check(next(r for r in rows if r["name"] == "Cube")["selected"],
      "and the first Outliner shows it")
press(control("Eye Light"))
check(objects()["Light"]["hide_viewport"], "its eye hides")
keys("ctrl+z")
check(not objects()["Light"]["hide_viewport"], "with one undo")
press(control("Render Light"))
check(objects()["Light"]["hide_render"], "its camera too")
keys("ctrl+z")
press(control("Filter 2"))
press(next(c for c in controls() if c["popup"] and c["label"] == "Lights"))
keys("esc")
check(not any(c["label"] == "Light" for c in controls()),
      "it filters on its own")
check(any(r["name"] == "Light" for r in state()["workspace"]["outliner_rows"]),
      "and the first keeps the row")
press(control("Filter 2"))
press(next(c for c in controls() if c["popup"] and c["label"] == "Lights"))
keys("esc")
# Double click renames, a drag parents, each one undo.
light = control("Light")
press(light)
press(light)
check(objects()["Light"]["selected"], "a double click selects")
app.call("text", text="X")
keys("enter")
check("LightX" in objects(), "and renames from here")
keys("ctrl+z")
check("Light" in objects(), "one undo")
wait(40)
a, b = control("Light")["rect"], control("Cube")["rect"]
s = state()["ui_scale"]
app.call("mouse", actions=[{"drag": [[(a[0] + 40) * s, (a[1] + a[3] / 2) * s],
                                     [(a[0] + 40) * s, (b[1] + b[3] / 2) * s]],
                            "button": "left"}])
wait()
o = objects()
check(o["Light"]["parent"] == o["Cube"]["index"], "a drag here parents")
keys("ctrl+z")
check(objects()["Light"]["parent"] == -1, "one undo")
# Onto a row's top edge: beside it, ahead of it, not into it.
a, b = control("Light")["rect"], control("Cube")["rect"]
check(a[1] > b[1], "the light starts below the cube")
app.call("mouse", actions=[{"drag": [[(a[0] + 40) * s, (a[1] + a[3] / 2) * s],
                                     [(a[0] + 40) * s, (b[1] + 2) * s]],
                            "button": "left"}])
wait()
check(objects()["Light"]["parent"] == -1, "an edge does not parent")
check(control("Light")["rect"][1] < control("Cube")["rect"][1], "a drag reorders")
keys("ctrl+z")
check(control("Light")["rect"][1] > control("Cube")["rect"][1], "one undo")
keys("ctrl+shift+z")
check(control("Light")["rect"][1] < control("Cube")["rect"][1], "and redo")
keys("ctrl+z")
choose_mode("2: View Layer", "Blender File")
check(has("2: Blender File") and any(r["name"] == "Cube" for r in rows),
      "it has a mode of its own, the first keeps its tree")
shot("second_file")
press(control("Close"))
check(not has("2: Blender File"), "it closes")
print("all passed")
