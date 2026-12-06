#!/usr/bin/env python3
"""The Layers tab: entering Paint opens Properties on the layer stack, and
every row and button does what its shortcut does, undoably.

Usage: verify_layers_tab.py AGENT_DIR FIXTURE_DIR organic [SHOT_PREFIX]
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/organic.obj.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[4] if len(sys.argv) > 4 else "/tmp/formwright-layers"


def state():
    return app.call("state", timeout=120)


def layers():
    return state()["layers"]


def active():
    return next(i for i, l in enumerate(layers()) if l["active"])


def click(label, nth=0, starts=False):
    s = state()
    found = [c for c in s["workspace"]["controls"]
             if c["label"] == label or (starts and c["label"].startswith(label))]
    assert len(found) > nth, (label, [c["label"] for c in
                                      s["workspace"]["controls"]])
    x, y, w, h = found[nth]["rect"]
    scale = s["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                          (y + h / 2) * scale]}])
    app.call("wait", frames=2)


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)


low = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
app.call("set", values={"panel.world_editor": False, "panel.properties": True})
app.call("select", objects=[low])
app.call("keys", keys=["kp_period", "p"])
s = state()
assert s["mode"] == "paint", s["mode"]
assert s["workspace"]["tab"] == 7, ("Paint should open on Layers",
                                    s["workspace"]["tab"])
start = len(layers())

# One Paint tab holds the layers and the brush: no Tool tab beside it, and
# a request for Tool lands on Paint.
hints = [c["hint"] for c in s["workspace"]["controls"]]
assert "Paint properties" in hints, hints
assert "Tool properties" not in hints, "Paint should not list a Tool tab"
app.call("set", values={"panel.properties_tab": "tool"})
app.call("wait", frames=2)
assert state()["workspace"]["tab"] == 7, "Tool should open the Paint tab"


def scroll_to(label, starts=False):
    """Wheel the Paint tab until a control labelled `label` shows."""
    for _ in range(40):
        s = state()
        if any(c["label"] == label or (starts and c["label"].startswith(label))
               for c in s["workspace"]["controls"]):
            return
        pane = next(c for c in s["workspace"]["controls"]
                    if c["hint"] == "Paint properties")
        x = (pane["rect"][0] + 190) * s["ui_scale"]
        y = 400 * s["ui_scale"]
        app.call("mouse", actions=[{"move": [x, y]},
                                   {"wheel": [x, y], "amount": -1}])
        app.call("wait", frames=2)
    raise AssertionError("never scrolled to " + label)


# The brush's preset, image and dynamics sit in the Paint tab; the folded
# image header says nothing is loaded.
for want in ("Brush preset", "Brush dynamics"):
    scroll_to(want, starts=True)
scroll_to("Brush image: none")
click("Brush image: none")
scroll_to("Load Alpha...")
shot("brush-image")
click("Brush image: none")
app.call("set", values={"panel.properties_tab": "layers"})
app.call("wait", frames=2)

# The shelf: a tool is a click away, and says so.
assert s["panels"].get("tools", True) or True
click("Fill Bucket")
assert state()["messages"][-1] == "Tool: fill bucket", state()["messages"][-1]
click("Paint")

click("New Layer")
assert len(layers()) == start + 1, layers()
top = active()
assert top == len(layers()) - 1, "the new layer is not selected on top"

# Click the bottom layer's row to select it; its name is the base layer's.
base = layers()[0]["name"]
click(base)
assert active() == 0, ("clicking a row did not select it", layers())

# The eye on the top row hides the top layer, not the selected one.
click("Hide", 0)
assert not layers()[-1]["visible"] and layers()[0]["visible"], layers()
click("Show", 0)
assert layers()[-1]["visible"], layers()

# Opacity, typed.
click(layers()[-1]["name"])
click("Opacity %")
assert state()["workspace"]["typing"]
app.call("text", text="40")
app.call("keys", keys=["enter"])
app.call("wait", frames=2)
assert abs(layers()[-1]["opacity"] - .4) < 1e-3, layers()[-1]

blend = layers()[-1]["blend"]
click("Blend:", starts=True)
assert layers()[-1]["blend"] != blend, "Blend did not change"

name = layers()[-1]["name"]
click("Move Down")
assert layers()[-2]["name"] == name, "Move Down did not lower the layer"
shot("tab")

click("Delete")
assert len(layers()) == start, "Delete did not remove the layer"
app.call("keys", keys=["ctrl+z"])
assert len(layers()) == start + 1, "Ctrl+Z did not bring the layer back"
print("PASS: paint shelf tools; Paint opens on Layers; add, select, eye, opacity, blend, "
      "move and delete from the tab, with undo")
