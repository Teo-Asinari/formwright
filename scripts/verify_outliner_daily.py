#!/usr/bin/env python3
"""Exercise the Outliner's everyday edits by real mouse and keyboard input, on
an isolated running Formwright: the active collection, parenting by drag,
duplicate, copy and paste, the eye's modifiers, selection and hiding.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_outliner_daily.py DIR SHOT_PREFIX
"""
import struct
import sys
import zlib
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
    return {r["name"]: r for r in state()["workspace"]["outliner_rows"]}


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


def control(label, popup=False):
    return next(c for c in controls()
                if c["label"] == label and (c["popup"] or not popup))


def name_rect(name):
    x, y, w, h = rows()[name]["rect"]
    return [x + 60.0, y, 60.0, h]


def eye_rect(name, render=False):
    x, y, w, h = rows()[name]["rect"]
    return [x + w - (32.0 if render else 64.0), y, 16.0, h]


def click_row(name, mods=""):
    press(name_rect(name), mods=mods)
    wait(40)  # not a double click on the next one


def add_primitive(label):
    press(control("Add")["rect"])
    press(control(label, popup=True)["rect"])
    wait()


def drag(a, b):
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"drag": [[a[0] * s, a[1] * s],
                                         [b[0] * s, b[1] * s]],
                                "button": "left"}])
    wait()


def drag_row_onto(name, onto):
    x, y, w, h = name_rect(name)
    tx, ty, tw, th = rows()[onto]["rect"]
    drag((x + 30.0, y + h / 2), (x + 30.0, ty + th / 2))


def near(a, b):
    return all(abs(p - q) < 1e-2 for p, q in zip(a, b))


def selected():
    return {n for n, o in objects().items() if o["selected"]}


def png_pixels(path):
    data = Path(path).read_bytes()
    at, idat, w, h = 8, b"", 0, 0
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + n]
        if kind == b"IHDR":
            w, h, depth, colour = struct.unpack(">IIBB", body[:10])
            channels = {2: 3, 6: 4}[colour]
        elif kind == b"IDAT":
            idat += body
        at += 12 + n
    raw = zlib.decompress(idat)
    stride = w * channels
    rows_out, prev = [], bytes(stride)
    p = 0
    for _ in range(h):
        f = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        for i in range(stride):
            a = line[i - channels] if i >= channels else 0
            b = prev[i]
            c = prev[i - channels] if i >= channels else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if pa <= pb and pa <= pc else b if pb <= pc else c
                line[i] = (line[i] + pr) & 255
        rows_out.append(bytes(line))
        prev = line
    return w, h, channels, rows_out


def brightness_at_centre(name):
    reply = app.call("screenshot", path=prefix + name + ".png")
    w, h, channels, pixels = png_pixels(reply["wsl_path"])
    # The middle of the viewport, where the default cube is; off the dashed
    # axis line that runs down the exact centre.
    x, y = int(w * 0.46), int(h * 0.48)
    return sum(pixels[y][x * channels + i] for i in range(3)) / 3


wait(10)
PRIM = "UV Sphere"

# --- the active collection
press(control("New Collection")["rect"])
check(rows()["Collection"]["active_collection"], "a new collection is active")
add_primitive(PRIM)
o = objects()
sphere_index = o["UV Sphere"]["parent"]
check(state()["objects"][sphere_index]["name"] == "Collection",
      "what is added goes into the active collection")
app.call("screenshot", path=prefix + "active.png")
click_row("Light")
check(not rows()["Collection"]["active_collection"],
      "clicking something at the root makes the root active")
click_row("UV Sphere")
check(rows()["Collection"]["active_collection"],
      "clicking something in a collection makes it active")

# --- parenting by drag, staying put
click_row("Cube")
press(control("Object")["rect"])
loc = control("Location X")
press(loc["rect"])
app.call("text", text="2")
keys("enter")
wait()
check(abs(objects()["Cube"]["world_center"][0] - 2.0) < 1e-2,
      "the panel moved the cube, so its children would inherit that")
before = objects()["UV Sphere"]["world_center"]
sphere_parent = objects()["UV Sphere"]["parent"]
cube_index = next(o["index"] for o in state()["objects"] if o["name"] == "Cube")
click_row("UV Sphere")
drag_row_onto("UV Sphere", "Cube")
check(objects()["UV Sphere"]["parent"] == cube_index, "a drag parents to an object")
wait(4)
check(near(objects()["UV Sphere"]["world_center"], before),
      "and the object does not move: %s" % objects()["UV Sphere"]["world_center"])
keys("ctrl+z")
check(objects()["UV Sphere"]["parent"] == sphere_parent and
      near(objects()["UV Sphere"]["world_center"], before),
      "one undo puts it back")
keys("ctrl+shift+z")
check(objects()["UV Sphere"]["parent"] == cube_index and
      near(objects()["UV Sphere"]["world_center"], before), "redo parents it again")

# --- duplicate: a tree of independent copies
click_row("Cube")
keys("shift+d")
o = objects()
check("Cube.001" in o and "UV Sphere.001" in o, "Shift+D copies what it holds")
check(state()["objects"][o["UV Sphere.001"]["parent"]]["name"] == "Cube.001",
      "and the tree")
check(o["Cube.001"]["first_draw"] != o["Cube"]["first_draw"],
      "with geometry of its own")
check(near(o["Cube.001"]["world_center"], o["Cube"]["world_center"]),
      "in the same place")
first = o["Cube"]["first_draw"]
copy_first = o["Cube.001"]["first_draw"]
keys("ctrl+alt+r")
o = objects()
check(o["Cube.001"]["first_draw"] != copy_first, "the copy can be remeshed")
check(o["Cube"]["first_draw"] == first, "and the original stays as it was")
keys("ctrl+z")
keys("ctrl+z")
check("Cube.001" not in objects() and "UV Sphere.001" not in objects(),
      "undo removes the whole copy in one step")
click_row("Cube")
keys("shift+d")
n = len(objects())
keys("ctrl+z")
check(len(objects()) == n - 2, "one Ctrl+Z takes a duplicate of two")
keys("ctrl+shift+z")
check(len(objects()) == n, "and redo restores both")
keys("ctrl+z")

# --- copy and paste
click_row("Cube")
keys("ctrl+c")
click_row("Collection")
keys("ctrl+v")
o = objects()
check("Cube.001" in o and "UV Sphere.001" in o, "paste makes a copy")
check(state()["objects"][o["Cube.001"]["parent"]]["name"] == "Collection",
      "in the active collection")
check(near(o["Cube.001"]["world_center"], o["Cube"]["world_center"]),
      "where it was copied from")
keys("ctrl+z")
check("Cube.001" not in objects(), "one undo removes it")

# --- the eye
click_row("Light")
press(eye_rect("Cube"), mods="ctrl")
o = objects()
check(not o["Cube"]["hide_viewport"] and not o["UV Sphere"]["hide_viewport"],
      "Ctrl+click isolates it and what it holds")
check(o["Light"]["hide_viewport"] and o["Collection"]["hide_viewport"],
      "and hides the rest")
check(selected() == {"Light"}, "and changes no selection")
keys("ctrl+z")
check(not objects()["Light"]["hide_viewport"], "one undo ends it")
press(eye_rect("Cube"), mods="shift")
o = objects()
check(o["Cube"]["hide_viewport"] and o["UV Sphere"]["hide_viewport"],
      "Shift+click takes what it holds")
keys("ctrl+z")
press(eye_rect("Cube", render=True), mods="shift")
o = objects()
check(o["Cube"]["hide_render"] and o["UV Sphere"]["hide_render"],
      "the render column too")
keys("ctrl+z")

# --- a hidden collection hides what it holds
click_row("Cube")
drag_row_onto("Cube", "Collection")
shown = brightness_at_centre("in_shown")
check(True, "cube brightness shown %.0f" % shown)
press(eye_rect("Collection"))
o = objects()
check(o["Collection"]["hide_viewport"] and not o["Cube"]["hide_viewport"],
      "the collection is hidden")
gone = brightness_at_centre("in_hidden")
check(gone < shown - 5, "and so is what it holds (%.0f to %.0f)" % (shown, gone))
keys("ctrl+z")
keys("ctrl+z")

# --- New Collection in the Ctrl+M list
click_row("Light")
n = len(objects())
keys("ctrl+m")
app.call("screenshot", path=prefix + "ctrl_m.png")
keys("k")
keys("enter")
o = objects()
made = state()["objects"][o["Light"]["parent"]]
check(len(o) == n + 1 and made["collection"], "Ctrl+M makes a collection")
keys("ctrl+z")
o = objects()
check(len(o) == n and o["Light"]["parent"] == -1, "one undo takes it all back")

# --- selection
last = list(rows().values())[-1]["rect"]
below = (last[0] + 100.0, last[1] + last[3] + 40.0)
click_row("Light")
press([below[0], below[1], 2.0, 2.0])
check(selected() == set(), "clicking empty space deselects")
keys("a")
check(selected() == set(objects()), "A selects everything")
keys("alt+a")
check(selected() == set(), "Alt+A clears it")
click_row("Light")
keys("ctrl+i")
check("Light" not in selected() and len(selected()) == len(objects()) - 1,
      "Ctrl+I inverts")
keys("alt+a")
top = list(rows().values())[0]["rect"]
ui = state()["ui_scale"]
app.call("mouse", actions=[
    {"down": [below[0] * ui, below[1] * ui], "button": "left"},
    {"move": [(below[0] + 20.0) * ui, (top[1] + 2.0) * ui], "button": "left"}])
wait()
app.call("screenshot", path=prefix + "box_drag.png")
app.call("mouse", actions=[
    {"up": [(below[0] + 20.0) * ui, (top[1] + 2.0) * ui], "button": "left"}])
wait()
check(selected() == set(rows()), "a box from empty space takes the rows")
app.call("screenshot", path=prefix + "box_end.png")
keys("alt+a")
cube = rows()["Cube"]["rect"]
drag((cube[0] + 230.0, cube[1] + cube[3] / 2),
     (cube[0] + 230.0, cube[1] + cube[3] * 1.5))
check(len(selected()) == 2, "a box from a row's blank part: %s" % selected())
click_row("Cube")
keys("ctrl+shift+a")
check({"Cube", "UV Sphere"} <= selected(), "select hierarchy adds what it holds")
press(name_rect("Cube"), button="right")
app.call("screenshot", path=prefix + "menu.png")
check(any(c["popup"] and c["label"] == "Duplicate" for c in controls()) or
      any(c["popup"] and "uplicate" in c["label"] for c in controls()),
      "the row's menu offers duplicate")
keys("esc")

# --- hide and reveal keys
click_row("Light")
keys("ctrl+h")
check(objects()["Light"]["hide_viewport"], "Ctrl+H hides the selection")
keys("alt+h")
check(not objects()["Light"]["hide_viewport"], "Alt+H shows everything")
keys("ctrl+z")
check(objects()["Light"]["hide_viewport"], "undo")
keys("ctrl+z")
check(not objects()["Light"]["hide_viewport"], "undo again")
keys("ctrl+shift+h")
o = objects()
check(not o["Light"]["hide_viewport"] and o["Cube"]["hide_viewport"],
      "Ctrl+Shift+H hides the others")
keys("ctrl+z")
print("all passed")
