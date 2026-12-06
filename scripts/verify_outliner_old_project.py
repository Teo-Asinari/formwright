#!/usr/bin/env python3
"""A project written before links and instances opens with its tree as it was.

Launch formwright_viewport --headless --agent DIR
tests/data/projects/v32_collection_tree.andcc, then run
    verify_outliner_old_project.py DIR SHOT_PREFIX
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
app.call("wait", frames=15)
state = app.call("state")
listed = [(r["name"], r["depth"]) for r in state["workspace"]["outliner_rows"]]
print(listed)
# A project opens with its roots open, as it always has.
assert listed == [("Props", 0), ("Mesh", 1), ("Sun", 0)], listed
x, y, w, h = state["workspace"]["outliner_rows"][1]["rect"]
ui = state["ui_scale"]
app.call("mouse", actions=[{"click": [(x + 14 + 2 * 18 + 8) * ui, (y + h / 2) * ui],
                            "button": "left"}])
app.call("wait", frames=6)
state = app.call("state")
listed = [(r["name"], r["depth"]) for r in state["workspace"]["outliner_rows"]
          if r["kind"] == 0]
print(listed)
assert listed == [("Props", 0), ("Mesh", 1), ("Child", 2), ("Sun", 0)], listed
objects = {o["name"]: o for o in state["objects"]}
assert objects["Mesh"]["hide_render"] and objects["Child"]["hide_viewport"]
assert all(not o["exclude"] and not o["holdout"] for o in state["objects"])
app.call("screenshot", path=sys.argv[2] + "old_project.png")
print("all passed")
