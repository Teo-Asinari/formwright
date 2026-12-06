#!/usr/bin/env python3
"""Check the shading popup over an isolated running World Editor.

Usage: verify_world_view_menu.py AGENT_DIR
Exercises keyboard, pointer, maximized-canvas routing and GPU startup.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])


def state():
    return app.call("state", timeout=20)


def check(mode):
    current = state()
    assert current["shading"].lower().replace("_", " ") == mode.lower(), current["shading"]
    assert current["node_editor"]["open"], "shading choice closed the World Editor"
    print("PASS:", mode, "with World Editor open", flush=True)


app.call("set", values={"render.gpu": False, "panel.world_editor": True})
for maximized in (False, True):
    if maximized:
        app.call("keys", keys=["ctrl+space"])
    for key, mode in (("1", "Wireframe"), ("2", "Solid"),
                      ("3", "Material"), ("4", "Rendered"),
                      ("5", "Path Traced")):
        app.call("keys", keys=["z", key], timeout=20)
        check(mode)
    app.call("keys", keys=["z", "escape"])
    assert state()["node_editor"]["open"], "Escape dismissed the editor under the menu"
    # The popup is centred in logical UI pixels, with five 36px rows.
    # Aim at the centre of each row so status-line font differences cannot
    # put the click over an adjacent choice.
    for row, mode in ((3, "Rendered"), (1, "Solid"), (4, "Path Traced")):
        app.call("keys", keys=["z"])
        current = state()
        scale = current["ui_scale"]
        width, height = (v / scale for v in current["screen"])
        top = (height - 32 - (132 + 5 * 36)) / 2
        app.call("mouse", actions=[{"click": [width / 2 * scale,
                                             (top + 50 + row * 36 + 18) * scale],
                                    "button": "left"}], timeout=20)
        check(mode)
    if maximized:
        app.call("keys", keys=["ctrl+space"])

# Starting the GPU may compile a new Vulkan pipeline. Requests and menu
# selection must continue to complete while that work is in flight.
app.call("set", values={"render.gpu": True})
app.call("keys", keys=["z", "5"], timeout=20)
check("Path Traced")
app.call("keys", keys=["z", "2"], timeout=20)
check("Solid")
app.call("set", values={"panel.world_editor": False})
print("World Editor shading-menu checks passed", flush=True)
