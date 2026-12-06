#!/usr/bin/env python3
"""Exercise the Outliner's model by real mouse and keyboard input, on an
isolated running Formwright: the Scene Collection's row, links, parenting that
keeps a collection, collection instances and a mesh's contents rows.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_outliner_arch.py DIR SHOT_PREFIX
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
    return state()["workspace"]["outliner_rows"]


def row(name, nth=0):
    return [r for r in rows() if r["name"] == name][nth]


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
    return next(c for c in controls()
                if c["popup"] and c["label"].startswith(label))


def name_rect(r):
    x, y, w, h = r["rect"]
    return [x + 110.0, y, 40.0, h]


def click_row(name, nth=0):
    press(name_rect(row(name, nth)))
    wait(40)


def chevron(name):
    r = row(name)
    x, y, w, h = r["rect"]
    return [x + 14.0 + (r["depth"] + 1) * 18.0 + 6.0, y, 10.0, h]


def drag_to(a, b_y):
    s = state()["ui_scale"]
    x = a[0] + 110.0
    app.call("mouse", actions=[{"drag": [[x * s, (a[1] + a[3] / 2) * s],
                                         [x * s, b_y * s]], "button": "left"}])
    wait()


def drag_onto(name, onto):
    b = row(onto)["rect"]
    drag_to(row(name)["rect"], b[1] + b[3] / 2)


def names():
    return [r["name"] for r in rows()]


wait(10)
scene_row = state()["workspace"]["scene_row"]
check(state()["workspace"]["scene_active"], "the Scene Collection starts active")

# Two collections, a cube in the first.
press(control("New Collection")["rect"])
wait(40)
press(scene_row)
check(state()["workspace"]["scene_active"], "its row makes the root active")
check(not any(o["selected"] for o in state()["objects"]), "and clears the selection")
press(control("New Collection")["rect"])
wait(40)
o = objects()
check(o["Collection 2"]["parent"] == -1, "so the next one is at the root")
drag_onto("Cube", "Collection")
col = o["Collection"]["index"]
col2 = o["Collection 2"]["index"]
check(objects()["Cube"]["parent"] == col, "the cube in the first")

# --- link
click_row("Cube")
keys("ctrl+shift+m")
app.call("screenshot", path=prefix + "link_list.png")
keys("j")
keys("j")
keys("enter")
check(objects()["Cube"]["parent"] == col, "linking leaves where it is")
check(len([r for r in rows() if r["name"] == "Cube"]) == 2,
      "and it has a row in both: %s" % names())
holders = {r["holder"] for r in rows() if r["name"] == "Cube"}
check(holders == {col, col2}, "one under each")
app.call("screenshot", path=prefix + "linked.png")
keys("ctrl+z")
check(len([r for r in rows() if r["name"] == "Cube"]) == 1, "one undo unlinks")
keys("ctrl+shift+z")
check(len([r for r in rows() if r["name"] == "Cube"]) == 2, "redo links again")

# --- visible through either route
press([row("Collection")["rect"][0] + 294.0, row("Collection")["rect"][1], 12.0,
       row("Collection")["rect"][3]])
check(objects()["Collection"]["hide_viewport"], "one collection hidden")
from PIL import Image  # noqa: E402


def centre(name):
    reply = app.call("screenshot", path=prefix + name + ".png")
    image = Image.open(reply["wsl_path"]).convert("RGB")
    return sum(image.getpixel((int(image.width * 0.46), int(image.height * 0.48))))


wait(6)
through = centre("one_route")
press([row("Collection 2")["rect"][0] + 294.0, row("Collection 2")["rect"][1],
       12.0, row("Collection 2")["rect"][3]])
wait(6)
neither = centre("no_route")
check(through > neither + 30,
      "it shows through the other, and hides with both (%d, %d)" % (through, neither))
keys("ctrl+z")
keys("ctrl+z")

# --- unlink, from the row's own menu
press(name_rect(row("Cube", 1)), button="right")
app.call("screenshot", path=prefix + "unlink_menu.png")
press(popup("Unlink from")["rect"])
o = objects()
check(len([r for r in rows() if r["name"] == "Cube"]) == 1, "unlink leaves one row")
keys("ctrl+z")
check(len([r for r in rows() if r["name"] == "Cube"]) == 2, "one undo")
press(name_rect(row("Cube", 1)), button="right")
press(popup("Unlink from")["rect"])

# --- parenting keeps the collection
press(control("Add")["rect"])
press(popup("UV Sphere")["rect"])
wait()
drag_onto("UV Sphere", "Light")
o = objects()
check(o["UV Sphere"]["parent"] == o["Light"]["index"], "parented to the light")
sphere_rows = [r for r in rows() if r["name"] == "UV Sphere"]
check(any(r["holder"] == o["Light"]["index"] for r in sphere_rows),
      "a row under its parent")
check(len(sphere_rows) == 2, "and one still in its collection: %s" % names())
keys("ctrl+z")
o = objects()
check(o["UV Sphere"]["parent"] != o["Light"]["index"], "one undo")

# --- moving to the Scene Collection's row
click_row("UV Sphere")
drag_to(row("UV Sphere")["rect"], scene_row[1] + scene_row[3] / 2)
check(objects()["UV Sphere"]["parent"] == -1, "a drop on its row is the root")
keys("ctrl+z")

# --- a collection instance
tris_before = None
press(control("Add")["rect"])
press(popup("Collection Instance")["rect"])
app.call("screenshot", path=prefix + "instance_menu.png")
press(popup("Collection 2")["rect"]) if False else press(next(
    c for c in controls() if c["popup"] and c["label"] == "Collection")["rect"])
o = objects()
inst = [n for n in o if n.startswith("Collection.")]
check(len(inst) == 1, "the Empty: %s" % sorted(o))
click_row(inst[0])
press(control("Object")["rect"])
press(control("Location X")["rect"])
app.call("text", text="-3")
keys("enter")
wait(6)
reply = app.call("screenshot", path=prefix + "instance.png")
image = Image.open(reply["wsl_path"]).convert("RGB")
# With the Empty selected the rest are ghosts, and a copy is one of them.
ghost = sum(image.getpixel((int(image.width * 0.35), int(image.height * 0.42))))
source = sum(image.getpixel((int(image.width * 0.46), int(image.height * 0.48))))
check(abs(ghost - source) < 60, "the copy is a ghost like its source (%d, %d)" % (ghost, source))
base = Image.open(app.call("screenshot", path=prefix + "instance2.png")["wsl_path"])
# Move it back and the picture changes where it stood: a copy was drawn.
press(control("Location X")["rect"])
app.call("text", text="0")
keys("enter")
wait(6)
near = Image.open(app.call("screenshot", path=prefix + "instance3.png")["wsl_path"]).convert("RGB")
w, h = image.size
box = (int(w * 0.23), int(h * 0.15), int(w * 0.77), int(h * 0.92))
changed = sum(1 for a, b in zip(image.crop(box).getdata(), near.crop(box).getdata()) if a != b)
check(changed > 500, "the instance is drawn where the Empty is (%d pixels)" % changed)
keys("ctrl+z")  # back to 0
keys("ctrl+z")  # the first move
keys("ctrl+z")  # the Empty
check(not [n for n in objects() if n.startswith("Collection.")], "undo removes it")

# --- an instance casts a shadow in Rendered shading
def shadow_change(name):
    """Pixels over the view that turning shadows off changes."""
    # From the far side, where the copy is not in front of what it shades.
    yaw = app.call("get", names=["camera.yaw"])["camera.yaw"]
    app.call("set", values={"shading": "rendered", "camera.yaw": yaw + 3.14159})
    wait(10)
    on = Image.open(app.call("screenshot", path=prefix + name + "_on.png")["wsl_path"]).convert("RGB")
    keys("alt+d")
    wait(10)
    off = Image.open(app.call("screenshot", path=prefix + name + "_off.png")["wsl_path"]).convert("RGB")
    keys("alt+d")
    app.call("set", values={"shading": "solid", "camera.yaw": yaw})
    wait(4)
    w2, h2 = on.size
    region = (int(w2 * 0.23), int(h2 * 0.1), int(w2 * 0.77), int(h2 * 0.92))
    return sum(1 for a, b in zip(on.crop(region).getdata(), off.crop(region).getdata()) if a != b)


alone = shadow_change("shadow_alone")
press(control("Add")["rect"])
press(popup("Collection Instance")["rect"])
press(next(c for c in controls() if c["popup"] and c["label"] == "Collection")["rect"])
empty = [n for n in objects() if n.startswith("Collection.")][0]
click_row(empty)
press(control("Object")["rect"])
# Up the default sun's ray from the cube, so its shadow lands on it.
for axis, value in (("X", "1.2"), ("Y", "1.6"), ("Z", "1.2")):
    press(control("Location " + axis)["rect"])
    app.call("text", text=value)
    keys("enter")
keys("alt+a")
wait(6)
cast = shadow_change("shadow_cast")
check(cast > alone + 100, "the instance's shadow is in the map (%d pixels, %d without)" % (cast, alone))
for _ in range(4):
    keys("ctrl+z")

# --- a click in the view
keys("alt+a")
sc = state()["ui_scale"]
sw, sh = state()["screen"]
cube_at = [sw * 0.5 + 2, sh * 0.5 - 40]
app.call("mouse", actions=[{"click": cube_at, "button": "left"}])
wait()
print("picked", [n for n, v in objects().items() if v["selected"]])
check(any(v["selected"] for v in objects().values()),
      "a click on what is drawn selects it")
picked = next(n for n, v in objects().items() if v["selected"])
app.call("mouse", actions=[{"click": [sw * 0.5, sh * 0.15], "button": "left"}])
wait()
check(not any(v["selected"] for v in objects().values()),
      "a click on nothing clears it")
press(control("Filter")["rect"])
press(next(c for c in controls() if c["popup"] and c["label"] == "Selectable")["rect"])
keys("esc")
x, y, w, h = row(picked)["rect"]
press([x + w - 16.0 - 3 * 28.0 + 8.0, y, 12.0, h])
check(objects()[picked]["hide_select"], "made unselectable")
app.call("mouse", actions=[{"click": cube_at, "button": "left"}])
wait()
check(not objects()[picked]["selected"], "a click in the view passes over it")
keys("ctrl+z")
press(control("Filter")["rect"])
press(next(c for c in controls() if c["popup"] and c["label"] == "Selectable")["rect"])
keys("esc")

# --- a mesh's contents
press(chevron("Cube"))
listed = rows()
kinds = [r["kind"] for r in listed]
check(1 in kinds and 2 in kinds, "the chevron shows its mesh and material rows")
app.call("screenshot", path=prefix + "contents.png")
material = next(r for r in listed if r["kind"] == 2)
press(name_rect(material))
s = state()
check(s["workspace"]["tab"] == 2, "a material row opens the Material tab")
check(objects()["Cube"]["selected"], "with its object selected")
mesh = next(r for r in rows() if r["kind"] == 1)
press(name_rect(mesh))
check(state()["workspace"]["tab"] == 0, "the mesh row opens the Object tab")
click_row("Cube")
keys("j")
check(not objects()["Cube"]["selected"], "j leaves the cube, past its contents")
keys("k")
check(objects()["Cube"]["selected"], "and k comes back to it")
press(chevron("Cube"))
check(not any(r["kind"] for r in rows()), "the chevron folds them")
print("all passed")
