#!/usr/bin/env python3
"""Per-object Shade Flat / Shade Smooth from the command search and the
Object menu: only the selected mesh changes, undo/redo restore it, and the
setting survives save and reopen.

Usage: verify_shade_flat.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/ASSET.obj
(two meshes). Saves and reopens that disposable project.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

app = Formwright(sys.argv[1])
project = Path(sys.argv[2]) / f"{sys.argv[3]}.andcc"


def flat():
    return {o["name"]: o["flat_shading"] for o in app.call("state")["objects"]
            if o["draws"] > 0}


meshes = list(flat())
assert len(meshes) >= 2, meshes
target, other = meshes[0], meshes[1]
assert not any(flat().values()), flat()

app.call("select", objects=[target])
app.call("command", name="Shade Flat")
assert flat() == {target: True, other: False}, flat()
app.call("keys", keys=["ctrl+z"])
assert not flat()[target], "undo did not restore smooth shading"
app.call("keys", keys=["ctrl+shift+z"])
assert flat()[target], "redo did not restore flat shading"

# The Object menu lists both, enabled with a mesh selected.
controls = app.call("state")["workspace"]["controls"]
menu = next(c for c in controls
            if c["label"] == "Object" and c["rect"][1] < 40)  # the menu bar
x, y, w, h = menu["rect"]
scale = app.call("state")["ui_scale"]
app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                      (y + h / 2) * scale]}])
labels = {c["label"]: c for c in app.call("state")["workspace"]["controls"]}
assert app.call("state")["workspace"]["menu"] == 3, "the Object menu is shut"
for label in ("Shade Flat", "Shade Smooth", "Flat Shading: Whole View"):
    assert label in labels, sorted(labels)
assert labels["Shade Smooth"].get("enabled", True), labels["Shade Smooth"]
sx, sy, sw, sh = labels["Shade Smooth"]["rect"]
app.call("mouse", actions=[{"click": [(sx + sw / 2) * scale,
                                      (sy + sh / 2) * scale]}])
assert not flat()[target], "the Object menu's Shade Smooth did nothing"
app.call("command", name="Shade Flat")

app.call("keys", keys=["ctrl+s"])
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
assert flat() == {target: True, other: False}, ("not saved", flat())
print("PASS: per-object Shade Flat/Smooth from command search and Object "
      "menu; undo/redo; saved and reopened")
