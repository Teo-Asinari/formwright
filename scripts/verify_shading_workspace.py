#!/usr/bin/env python3
"""Exercise, by real mouse and keyboard input, the Shading mode, the Outliner's
drag and rename, and the Sculpt shelf, on an isolated running Formwright.

Launch formwright_viewport --headless --agent DIR SCENE, then run
    verify_shading_workspace.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})
prefix = sys.argv[2]


def state():
    return app.call("state")


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        raise SystemExit(1)


def scale():
    return state()["ui_scale"]


def controls():
    return state()["workspace"]["controls"]


def find(label):
    # An open menu's items first: "Object" is a Properties tab too.
    for c in sorted(controls(), key=lambda c: not c["popup"]):
        if c["label"].startswith(label):
            return c
    raise SystemExit("no control: " + label + "\n" +
                     ", ".join(c["label"] for c in controls()))


def centre(c):
    x, y, w, h = c["rect"]
    return (x + w / 2, y + h / 2)


def click_at(p):
    s = scale()
    app.call("mouse", actions=[{"click": [p[0] * s, p[1] * s], "button": "left"}])
    app.call("wait", frames=3)


def click(label):
    click_at(centre(find(label)))


def drag(a, b):
    s = scale()
    app.call("mouse", actions=[{"drag": [[a[0] * s, a[1] * s],
                                         [b[0] * s, b[1] * s]],
                                "button": "left"}])
    app.call("wait", frames=3)


def exact(label):
    return next(c for c in controls() if c["label"] == label)


def click_exact(label):
    click_at(centre(exact(label)))


def choose_mode(name):
    click_at(centre(next(c for c in controls() if c["dropdown"])))
    click(name)


def rows():
    return state()["workspace"]["outliner_rows"]


def row(name):
    for r in rows():
        if r["name"] == name:
            return r
    raise SystemExit("no row: " + name + " in " + str([r["name"] for r in rows()]))


def shot(name):
    app.call("screenshot", path=prefix + name + ".png")


def editor():
    return state()["node_editor"]


def item(node, key, kind):
    for i in editor()["items"]:
        if i["node"] == node and i["key"] == key and i["is"] == kind:
            return i["at"]
    raise SystemExit(f"no {kind} {node}.{key}: " + str(editor()["items"])[:800])


app.call("set", values={"panel.properties": True, "panel.outliner": True})

# --- Shading mode
choose_mode("Shading")
e = editor()
check(e["open"] and e["surface"] and e["shading_workspace"], "Shading mode opens the Shader Editor")
check(e["material"] >= 0, "it shows the active material")
types = {n["type"] for n in e["nodes"]}
check({"principled_bsdf", "material_output"} <= types, "the graph shows what the material is")
shot("shading_open")
# --- the Material tab and the Principled BSDF are one set of values
def panel(n=0):
    return [c for c in controls() if c["label"] in ("H", "S", "V") and c["kind"] == "number"][n]


click_at(centre(panel(1)))
app.call("text", text="0.6")
app.call("keys", keys=["enter"])
click_at(centre(panel(0)))
app.call("text", text="90")
app.call("keys", keys=["enter"])
app.call("wait", frames=3)
sw = next(i for i in editor()["items"] if i["node"] == "Principled BSDF" and i["key"] == "base_color" and i["is"] == "swatch")
click_at(sw["at"])
app.call("wait", frames=3)
check(abs(editor()["picker"]["hsv"][0] - 90) < 0.01, "the Material tab's hue reaches the node")
bar = editor()["picker"]["bars"][4]  # S
drag((bar[0] + bar[2] * 0.4, bar[1] + 8), (bar[0] + bar[2] * 0.7, bar[1] + 8))
app.call("keys", keys=["escape"])
app.call("wait", frames=5)
check(abs(panel(0)["value"] - 90) < 0.01, f"and stays after a node edit: {panel(0)['value']}")
check(abs(panel(1)["value"] - 0.7) < 0.03, f"the node's saturation reaches the tab: {panel(1)['value']}")
# A vector input's three fields drag too.
radius = [i for i in editor()["items"] if i["key"] == "subsurface_radius" and i["is"] == "number"]
check(len(radius) == 3, "a vector input has three fields")
tab_radius = panel(9)["value"]
drag(radius[0]["at"], (radius[0]["at"][0] + 40.0, radius[0]["at"][1]))
app.call("wait", frames=5)
check(panel(9)["value"] != tab_radius, f"its field drags: {tab_radius} to {panel(9)['value']}")
# Add a Checker with the menu's search, as a user would, and wire it in.
s = scale()
top = editor()["bar_top"]
place = (420.0, top + 140.0)
app.call("mouse", actions=[{"move": [place[0] * s, place[1] * s]}])
app.call("wait", frames=2)
app.call("keys", keys=["shift+a"])
app.call("text", text="checker")
app.call("keys", keys=["enter"])
app.call("wait", frames=3)
click_at(place)
names = [n["name"] for n in editor()["nodes"]]
checker = next(n["name"] for n in editor()["nodes"] if n["type"] == "checker_texture")
print("nodes", names)
drag(item(checker, "color", "output"), item("Principled BSDF", "base_color", "input"))
check(not editor()["error"], "linking gave no error: " + editor()["error"])
app.call("wait", frames=3)
check(not panel(0)["enabled"], "a linked input locks its Material tab field")
app.call("wait", frames=40)
shot("shading_checker")

# --- the bar between them drags, by its edge, handle or empty part
top = editor()["bar_top"]
drag((300.0, top - 3.0), (300.0, top - 103.0))
moved = editor()["bar_top"]
check(abs(moved - (top - 100)) <= 2, f"dragging the bar's edge resizes: {top} to {moved}")
drag((800.0, moved + 6.0), (800.0, moved + 56.0))
handle = editor()["bar_top"]
check(abs(handle - (moved + 50)) <= 2, f"so does its handle: {moved} to {handle}")
drag((1200.0, handle + 14.0), (1200.0, handle + 64.0))
again = editor()["bar_top"]
check(abs(again - (handle + 50)) <= 2, f"so does its empty part: {handle} to {again}")
shot("shading_resized")

# --- a colour field opens a picker whose bars change the colour
def swatch(node, key):
    for i in editor()["items"]:
        if i["node"] == node and i["key"] == key and i["is"] == "swatch":
            return i
    raise SystemExit("no swatch " + str(editor()["items"])[:600])


sw = swatch(checker, "color1")
click_at(sw["at"])
app.call("wait", frames=3)
shot("shading_picker")
pick = editor()["picker"]
check(pick is not None, "clicking a colour opens the picker")
before_doc = pick["color"]
bar = pick["bars"][4]  # S
drag((bar[0] + bar[2] * 0.9, bar[1] + bar[3] / 2), (bar[0] + bar[2] * 0.1, bar[1] + bar[3] / 2))
app.call("wait", frames=2)
after_doc = editor()["picker"]["color"]
print("bars", pick["bars"][4], "at", bar[0] + bar[2] * 0.1)
check(abs(editor()["picker"]["hsv"][1] - 0.1) < 0.03, f"the S bar sets saturation: {before_doc} to {after_doc}")
shot("shading_picker_changed")
# The wheel sets hue and saturation; a number can be typed.
wheel = pick["bars"][0]
drag((wheel[0] + wheel[2] * 0.9, wheel[1] + wheel[3] / 2), (wheel[0] + wheel[2] * 0.95, wheel[1] + wheel[3] / 2))
c = editor()["picker"]["color"]
check(c[0] > c[1] + 0.1 and c[0] > c[2] + 0.1, f"the wheel's right edge is red: {c}")
b_row = pick["bars"][5]  # V's number
click_at((b_row[0] + b_row[2] + 25.0, b_row[1] + b_row[3] / 2))
app.call("text", text="0.25")
for key in ["0", ".", "2", "5", "enter"]:
    app.call("keys", keys=[key])
app.call("wait", frames=3)
c = editor()["picker"]["color"]
check(abs(max(c) - 0.25) < 0.01, f"V's number can be typed: {c}")
shot("shading_wheel")
app.call("keys", keys=["escape"])
app.call("wait", frames=30)
shot("shading_colour_baked")

# --- one panel, with its graph on a tab
def tab(label, x):
    drag  # keep the helper list flat
    click_at((x, editor()["bar_top"] + 14.0))


tab("World", 90.0)
e = editor()
check(e["open"] and not e["surface"] and not e["compositor"], "the World tab shows the world in the same panel")
check(not e["shading_workspace"], "and leaves the Shading mode")
shot("panel_world")
tab("Compositor", 190.0)
check(editor()["compositor"], "the Compositor tab shows the compositor")
tab("Shader", 290.0)
e = editor()
check(e["surface"] and e["shading_workspace"], "the Shader tab comes back")
check(any(n["type"] == "checker_texture" for n in e["nodes"]), "with its graph")

# --- leaving
choose_mode("Object")
check(not editor()["open"] and not editor()["surface"], "another mode closes the Shader Editor")

# --- Sculpt shelf
choose_mode("Sculpt")
app.call("wait", frames=10)
check(not state()["workspace"]["tools"], "Sculpt has no left panel")
check(state()["workspace"]["tab"] == 1, "it opens the Tool tab")
labels = [c["label"] for c in controls()]
for want in ("Voxel", "Surface", "Draw", "Stamp", "Tube"):
    check(want in labels, "the shelf shows " + want)
# From either kind of sculpting, T reaches the Stamp.
if exact("Surface")["active"]:
    print("sculpt opened on the surface")
    app.call("keys", keys=["t"])
    app.call("wait", frames=20)
    check(exact("Voxel")["active"], "T on the surface goes to voxels")
else:
    check(exact("Draw")["active"], "the Draw brush is the first tool")
    app.call("keys", keys=["t"])
    app.call("wait", frames=3)
check(exact("Stamp")["active"], "T cycles to Stamp")
app.call("keys", keys=["t"])
app.call("wait", frames=3)
check(exact("Tube")["active"], "T cycles to Tube")
app.call("keys", keys=["t"])
app.call("wait", frames=3)
before = state()["camera"]
hidden_before = shot("sculpt_all")
app.call("keys", keys=["/"])
app.call("wait", frames=5)
s_now = state()
check(s_now["panels"]["sculpt_isolate"], "/ isolates the mesh")
print("camera", before["target"], before["distance"], "->",
      s_now["camera"]["target"], s_now["camera"]["distance"])
# A mesh already at the view's centre has only its distance to change.
check(s_now["camera"]["target"] != before["target"] or
      s_now["camera"]["distance"] != before["distance"], "and frames it")
shot("sculpt_isolated")
app.call("keys", keys=["/"])
app.call("wait", frames=5)
s_now = state()
check(not s_now["panels"]["sculpt_isolate"], "/ again brings the rest back")
check(s_now["camera"]["target"] == before["target"] and s_now["camera"]["distance"] == before["distance"], "and the view")
# And with the outliner closed, as it often is.
app.call("set", values={"panel.outliner": False})
app.call("wait", frames=2)
app.call("keys", keys=["/"])
app.call("wait", frames=3)
check(state()["panels"]["sculpt_isolate"], "/ works with the outliner closed")
app.call("keys", keys=["/"])
app.call("wait", frames=3)
app.call("set", values={"panel.outliner": True})
app.call("wait", frames=2)
app.call("keys", keys=["/"])
app.call("wait", frames=3)
choose_mode("Object")
app.call("wait", frames=5)
check(not state()["panels"]["sculpt_isolate"], "leaving Sculpt ends isolation")
check(state()["camera"]["target"] == before["target"], "and restores the view")
choose_mode("Sculpt")
app.call("wait", frames=10)
click("Stamp")
labels = [c["label"] for c in controls()]
check(any(l.strip() == "sphere" for l in labels), "Stamp shows its shapes")
shot("sculpt_voxel_stamp")
click_exact("Surface")
app.call("wait", frames=20)
labels = [c["label"] for c in controls()]
check(any(l.startswith("Detail:") for l in labels), "Surface sculpting shows dyntopo detail")
check("x Radius" in labels, "and its size")
shot("sculpt_surface")
click("Detail:")
check(find("Detail:")["label"] == "Detail: Constant", "Detail mode cycles")
click_exact("Voxel")
app.call("wait", frames=20)
choose_mode("Object")

# --- Outliner
names = [r["name"] for r in rows()]
print("rows", names)
a, b = names[1], names[-2]
ra, rb = row(a), row(b)
# Drag the last row above the first.
x = ra["rect"][0] + 90.0
drag((x, centre(rb)[1]), (x, ra["rect"][1] + 2.0))
check([r["name"] for r in rows()].index(b) < [r["name"] for r in rows()].index(a) ,
      "dragging a row reorders it")
shot("outliner_moved")
app.call("keys", keys=["ctrl+z"])
app.call("wait", frames=3)
check([r["name"] for r in rows()] == names, "undo puts it back")
# Into a collection, when the scene has one (a Blender file's Props).
if "Props" in names:
    mover = next(n for n in names if n not in ("Props", "Scene Collection"))
    r = row("Props")
    drag((x, centre(row(mover))[1]), (x, r["rect"][1] + r["rect"][3] / 2))
    after = [r["name"] for r in rows()]
    check(after.index(mover) > after.index("Props"), "a row drops into a collection")
    shot("outliner_collection")
    app.call("keys", keys=["ctrl+z"])
    app.call("wait", frames=3)
    # Props stays open, so its own children now show: compare what was listed.
    undone = [r["name"] for r in rows()]
    print("after undo", undone)
    check(undone.index(mover) < undone.index("Props"), "undo takes it back out")
    check([n for n in undone if n in names] == names, "and in its old place")
# Double click renames in place.
p = (x, centre(row(a))[1])
s = scale()
app.call("mouse", actions=[{"click": [p[0] * s, p[1] * s], "button": "left"},
                           {"click": [p[0] * s, p[1] * s], "button": "left"}])
app.call("wait", frames=3)
app.call("keys", keys=["backspace"] * 40)
app.call("text", text="Renamed In Place")
app.call("keys", keys=["enter"])
app.call("wait", frames=3)
check(any(r["name"] == "Renamed In Place" for r in rows()), "double click renames in place")
print("all good")
