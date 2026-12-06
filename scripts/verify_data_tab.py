#!/usr/bin/env python3
"""The Properties Data tab: a new primitive's parameters and a light's
settings live in Properties (as Blender's Object Data tab), not in panels
floating over the viewport.

Usage: verify_data_tab.py AGENT_DIR [FIXTURE_DIR ASSET]
AGENT_DIR is an isolated hidden session with any scene open.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
DATA = 5


def state():
    return app.call("state")


def control(label):
    s = state()
    scale = s["ui_scale"]
    c = next(c for c in s["workspace"]["controls"] if c["label"] == label)
    x, y, w, h = c["rect"]
    return [(x + w / 2) * scale, (y + h / 2) * scale]


def type_into(label, text):
    app.call("mouse", actions=[{"click": control(label)}])
    assert state()["workspace"]["typing"], f"clicking {label} did not type"
    app.call("text", text=text)
    app.call("keys", keys=["enter"])
    app.call("wait", frames=3)


def extent(name):
    o = next(o for o in state()["objects"] if o["name"] == name)
    g = o["world_geometry"]
    return [h - l for h, l in zip(g["high"], g["low"])]


app.call("set", values={"panel.world_editor": False, "panel.properties": True})
meshes = [o["name"] for o in state()["objects"] if o["draws"] > 0]

# A cube from Shift+A: the console closes and Properties shows its size.
app.call("keys", keys=["shift+a", "enter", "j", "enter"])
s = state()
assert "console" not in s["keys_live"], s["keys_live"]
assert s["workspace"]["tab"] == DATA, s["workspace"]["tab"]
cube = next(o["name"] for o in s["objects"] if o["selected"])
type_into("Size", "2")
assert all(abs(e - 2) < 1e-3 for e in extent(cube)), extent(cube)

# A light: its settings are in the same tab.
app.call("keys", keys=["shift+a", "j", "j", "j", "enter", "enter"])
app.call("keys", keys=["escape"]) if "console" in state()["keys_live"] else None
s = state()
assert s["workspace"]["tab"] == DATA, s["workspace"]["tab"]
light = next(o["name"] for o in s["objects"] if o["selected"])
type_into("Power", "100")
rows = {r["name"]: r["value"] for r in state()["fixture"]["rows"]}
assert rows["Power"] == "100", rows

# A plain mesh has no Data tab: Properties returns to Object.
app.call("select", objects=[meshes[0]])
assert state()["workspace"]["tab"] == 0, state()["workspace"]["tab"]

# F9 on the light with Properties hidden brings Properties back on Data.
app.call("set", values={"panel.properties": False})
app.call("select", objects=[light])
app.call("keys", keys=["f9", "escape"])
s = state()
assert s["panels"].get("properties", True) and s["workspace"]["tab"] == DATA, (
    s["panels"], s["workspace"]["tab"])
print("PASS: primitive parameters and light settings edit in the Properties "
      "Data tab; F9 opens it; plain meshes return to Object")
