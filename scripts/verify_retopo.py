#!/usr/bin/env python3
"""Retopo mode, end to end, as a user drives it.

Select the high-poly and choose Retopo: the shelf walks through Start /
Build / Check / Finish. Auto Retopo makes a closed all-quad mesh near the
face target (Ctrl+Z takes it back); four clicks on the surface make a quad;
Shift+drag from its open edge grows a strip; with Mirror X a quad gets its
mirrored twin; Done writes "<name>_retopo"; selecting that and choosing
Retopo again continues it with its quads; Tab leaves for UV Edit.

Usage: verify_retopo.py AGENT_DIR FIXTURE_DIR organic [SHOT_PREFIX]
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/organic.obj.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bake_flow  # noqa: E402
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[4] if len(sys.argv) > 4 else "/tmp/formwright-retopo"


def state():
    return app.call("state", timeout=120)


def retopo():
    return state()["retopo"]


def shot(label):
    path = str(Path(prefix + "-" + label + ".png").resolve())
    native = ("\\\\wsl.localhost\\Ubuntu" + path.replace("/", "\\")
              if str(app.dir).startswith("/mnt/") else path)
    app.call("wait", frames=3)
    app.call("screenshot", path=native)


def click(p, mods=None):
    action = {"click": p}
    if mods:
        action["mods"] = mods
    app.call("mouse", actions=[action])


names = [o["name"] for o in state()["objects"] if o["draws"] > 0]
high = next(n for n in names if "High" in n)
app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.outliner": False})
app.call("select", objects=[high])
app.call("keys", keys=["kp_period"])
app.call("command", name="Retopo (trace a low-poly)")
r = retopo()
assert r["on"] and r["quads"] == 0, r
s = state()
assert any(c["label"] == "Auto Retopo" for c in s["workspace"]["controls"])

# Auto: closed, all quads, near the target of 2000.
bake_flow.click(app, "Auto Retopo")
# It runs on a worker: the UI answers meanwhile, then the mesh lands.
assert retopo()["auto_running"], "Auto Retopo did not start on its worker"
for _ in range(200):
    app.call("wait", frames=5)
    if not retopo()["auto_running"]:
        break
r = retopo()
print("auto:", r)
assert r["triangles"] == 0 and r["open_edges"] == 0, r
assert 1400 < r["quads"] < 2700, r["quads"]
shot("auto")
app.call("keys", keys=["ctrl+z"])
assert retopo()["quads"] == 0, "Ctrl+Z did not take the auto mesh back"
# Started and cancelled with Esc: nothing changes.
bake_flow.click(app, "Auto Retopo")
app.call("keys", keys=["escape"])
r = retopo()
assert not r["auto_running"] and r["quads"] == 0, ("cancel", r)

# By hand: four clicks on the surface make a quad. Positions are from the
# view's centre, which sits in the area the panels leave clear.
w, h = state()["screen"]
shift = state()["view_shift"]
dx, dy = shift[0] * w / 2, -shift[1] * h / 2
quad = [[dx + w * .46, dy + h * .42], [dx + w * .52, dy + h * .42], [dx + w * .52, dy + h * .50],
        [dx + w * .46, dy + h * .50]]
for p in quad[:3]:
    click(p)
assert retopo()["pending"] == 3, retopo()
click(quad[3])
r = retopo()
assert r["quads"] == 1 and r["pending"] == 0 and r["open_edges"] == 4, r

# Shift+drag from its right edge grows a strip.
edge = [dx + w * .52, dy + h * .46]
app.call("mouse", actions=[{"move": edge, "mods": "shift"}])
assert retopo()["hover_edge"], "Shift did not find the open edge"
app.call("mouse", actions=[
    {"down": edge, "mods": "shift"},
    {"move": [dx + w * .545, dy + h * .46], "mods": "shift"},
    {"move": [dx + w * .57, dy + h * .46], "mods": "shift"},
    {"move": [dx + w * .595, dy + h * .46], "mods": "shift"},
    {"up": [dx + w * .595, dy + h * .46]}])
r = retopo()
print("strip:", r)
assert r["quads"] >= 2 and r["open_edges"] == 2 * r["quads"] + 2, r
shot("strip")

# Mirror X: a quad drawn gets its twin across the high-poly's own X.
app.call("keys", keys=["m"])
assert retopo()["mirror"]
before = retopo()["quads"]
for p in [[dx + w * .44, dy + h * .58], [dx + w * .50, dy + h * .58], [dx + w * .50, dy + h * .64],
          [dx + w * .44, dy + h * .64]]:
    click(p)
assert retopo()["quads"] == before + 2, ("no mirrored twin", retopo())

# Done writes <name>_retopo, as quads in pairs of triangles.
quads = retopo()["quads"]
app.call("keys", keys=["enter"])
s = state()
assert not s["retopo"]["on"]
out = next(o for o in s["objects"] if o["name"] == high + "_retopo")
assert out["selected"], "the retopo result is not selected"
print("done:", s["messages"][-1])
assert "Next: UV Edit" in s["messages"][-1], s["messages"][-1]

# Saved and reopened, the quads come back as Done marked them.
project = Path(sys.argv[2]) / f"{sys.argv[3]}.andcc"
app.call("keys", keys=["ctrl+s"])
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.outliner": False})
app.call("select", objects=[high + "_retopo"])

# Selecting it and choosing Retopo again continues it, quads and all.
app.call("command", name="Retopo (trace a low-poly)")
r = retopo()
assert r["on"] and r["quads"] == quads and r["output"] >= 0, (quads, r)
# Tab: done, then UV Edit on the result.
app.call("keys", keys=["tab"])
s = state()
assert not s["retopo"]["on"] and s["mode"] == "uv", (s["retopo"], s["mode"])
assert next(o for o in s["objects"]
            if o["name"] == high + "_retopo")["selected"], (
    "Tab should land UV Edit on the retopo result")
shot("uv")
print("PASS: retopo enter, auto quads with undo, click quad, shift strip, "
      "mirror twin, Done to <name>_retopo, save/reopen keeps quads, "
      "continue, Tab to UV Edit")
