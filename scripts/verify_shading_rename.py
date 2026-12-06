#!/usr/bin/env python3
"""Rename objects, collections and materials in the Shading workspace.

The workspace keeps the node editor open, which used to take every key, so
a rename started there could take typed text but never Enter: it never
committed, and F2 never started one.

Usage: verify_shading_rename.py AGENT_DIR
AGENT_DIR is an isolated hidden session with at least one mesh open.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])


def state():
    return app.call("state")


def names():
    return [o["name"] for o in state()["objects"]]


def centre(rect):
    x, y, w, h = rect
    scale = state()["ui_scale"]
    return [(x + w / 2) * scale, (y + h / 2) * scale]


def row(name):
    rows = {r["name"]: r for r in state()["workspace"]["outliner_rows"]}
    x, y, w, h = rows[name]["rect"]
    scale = state()["ui_scale"]
    return [(x + 90) * scale, (y + h / 2) * scale]


def control(label):
    return next(c["rect"] for c in state()["workspace"]["controls"]
                if c["label"] == label)


def type_name(text):
    app.call("keys", keys=["ctrl+a"])
    app.call("text", text=text)
    app.call("keys", keys=["enter"])


app.call("set", values={"panel.outliner": True, "panel.properties": True})
app.call("command", name="Shading")
assert state()["node_editor"]["open"], "the Shading workspace shows nodes"
mesh = next(o["name"] for o in state()["objects"] if o["draws"] > 0)

# F2 on the selected object.
app.call("select", objects=[mesh])
app.call("keys", keys=["f2"])
assert state()["keys_live"] == ["text"], state()["keys_live"]
type_name("Renamed_By_F2")
assert "Renamed_By_F2" in names(), names()
assert state()["keys_live"] != ["text"], "the rename stayed open"

# Escape abandons a rename without changing the name.
app.call("keys", keys=["f2"])
app.call("text", text="_unwanted")
app.call("keys", keys=["escape"])
assert "Renamed_By_F2" in names(), names()

# A double click on a collection row.
before = set(names())
app.call("mouse", actions=[{"click": centre(control("New Collection"))}])
collection = next(n for n in names() if n not in before)
point = row(collection)
app.call("mouse", actions=[{"click": point}, {"click": point}])
type_name("Renamed_Collection")
assert "Renamed_Collection" in names(), names()

# The Properties material Rename button.
app.call("select", objects=["Renamed_By_F2"])
app.call("mouse", actions=[{"click": centre(control("Rename"))}])
type_name("Renamed_Material")
messages = state()["messages"][-3:]
assert any("Material renamed to Renamed_Material" in m for m in messages), \
    messages
print("PASS: object (F2), collection (double click) and material (Properties)"
      " renames commit in the Shading workspace; Esc cancels")
