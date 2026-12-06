#!/usr/bin/env python3
"""The Bake tab, end to end, as a user drives it.

Ctrl+Alt+B on the low-poly opens Properties on Bake with Normal chosen and
the high-poly found automatically; the button bakes on a worker (the UI
keeps answering), the normal map lands on the low-poly's material and in a
PNG beside the project, and "Put the material back" undoes the material.
Then Base Color and AO bake together, and a 4K bake is cancelled.

Usage: verify_bake_tab.py AGENT_DIR FIXTURE_DIR hard-surface [SHOT_PREFIX]
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/ASSET.obj.
"""
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bake_flow  # noqa: E402
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
fixture_dir, asset = Path(sys.argv[2]), sys.argv[3]
prefix = sys.argv[4] if len(sys.argv) > 4 else "/tmp/formwright-bake-tab"


def state():
    return app.call("state", timeout=120)


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)


shutil.rmtree(fixture_dir / f"{asset}_bake", ignore_errors=True)
names = [o["name"] for o in state()["objects"] if o["draws"] > 0]
low = next(n for n in names if "Low" in n)
high = next(n for n in names if "High" in n)
app.call("set", values={"panel.world_editor": False, "panel.tools": False})
app.call("select", objects=[low])
s = bake_flow.open_tab(app)
assert s["bake"]["available"], s["bake"]
assert s["bake"]["source"] == high, ("auto source", s["bake"]["source"])
assert s["bake"]["maps"] == ["normal"], s["bake"]["maps"]
shot("open")

# Bake the default: Normal.
bake_flow.click(app, "Bake Normal")
running = state()["bake"]
done = bake_flow.wait_done(app)
print("report:", done["report"], "miss", done["miss_fraction"])
assert done["report"] and done["report"][0].startswith("Baked Normal at 2K"), done
assert done["miss_fraction"] < .01, done["miss_fraction"]
assert done["replaced"] > 0, "the normal map did not reach the material"
png = fixture_dir / f"{asset}_bake" / f"{low}_normal.png"
assert png.exists() and png.stat().st_size > 1000, png
shot("baked")

# Undo the material change from the tab.
bake_flow.click(app, "Put the material back")
assert state()["bake"]["replaced"] == 0

# Two more maps, one of them a PBR transfer.
bake_flow.click(app, "Base Color")
bake_flow.click(app, "AO")
assert sorted(state()["bake"]["maps"]) == ["ambient_occlusion",
                                           "base_color", "normal"]
bake_flow.click(app, "Bake 3 maps")
done = bake_flow.wait_done(app)
assert done["report"][0].startswith(
    "Baked Normal, Base Color, AO"), done["report"]
for name in ("base_color", "ambient_occlusion"):
    assert (fixture_dir / f"{asset}_bake" / f"{low}_{name}.png").exists()

# A 4K bake, cancelled while it runs.
bake_flow.click(app, "Size:")  # 2K -> 4K
assert "4K" in next(c["label"] for c in state()["workspace"]["controls"]
                    if c["label"].startswith("Size:"))
bake_flow.click(app, "Bake 3 maps")
assert state()["bake"]["running"], "the bake did not start on its worker"
bake_flow.click(app, "Cancel")
done = bake_flow.wait_done(app)
assert done["report"] == ["Bake cancelled; nothing changed."], done
print("PASS: Ctrl+Alt+B opens Bake on the low-poly with Normal and the "
      "high-poly preselected; bakes on a worker to the material and PNGs; "
      "material restore; PBR + AO maps; cancel")
