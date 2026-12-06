#!/usr/bin/env python3
"""Mirror symmetry on an off-centre object, voxel and surface sculpt.

Moves the organic benchmark's low mesh away from the world origin, sculpts
with Mirror X off to one side of the object, commits, and checks the
committed geometry is still centred on the object's own origin in X: the
mirrored dabs must land on the object's other side, not across world x = 0.

Usage: verify_sculpt_symmetry_offset.py AGENT_DIR FIXTURE_DIR organic
AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/organic.obj.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])

# Y opened surface sculpting when this was written.

app.call("set", values={"sculpt.voxel_default": False})
NAME = "Organic_Low"


def state():
    return app.call("state", timeout=180)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def obj():
    return next(o for o in state()["objects"] if o["name"] == NAME)


def balance(o):
    """How far the geometry's X extent sits off the object's origin."""
    low, high = o["world_geometry"]["low"], o["world_geometry"]["high"]
    return (low[0] + high[0]) / 2 - o["world_origin"][0], high[0] - low[0]


app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.tools": False})
app.call("select", objects=[NAME])
keys("g", "x", "1", ".", "5", "enter", "kp_period")
start = obj()
assert start["world_origin"][0] > 0.3, ("the object did not move off-centre", start["world_origin"])
before_offset, width = balance(start)
print(f"before: centre offset {before_offset:+.4f}, width {width:.4f}")

# Y enters surface sculpt; D then switches to voxels on the same object.
for mode in ("surface", "voxel"):
    app.call("select", objects=[NAME])
    keys("y")
    if mode == "voxel":
        keys("d")
    sculpt = state()
    assert sculpt["mode"] == "sculpt_" + mode, sculpt["mode"]
    prefix = "surface_brush." if mode == "surface" else "voxel_brush."
    app.call("set", values={prefix + "symmetry_x": True,
                            prefix + "strength": 1.0})
    w, h = sculpt["screen"]
    # Scrub at the object's right silhouette, which pushes its right edge
    # out; a mirror about the object's origin pushes the left edge out by
    # as much.
    edge = w * .87
    app.call("stroke", strokes=[
        {"points": [[edge, h * (.40 + .02 * (k % 2)), 1],
                    [edge, h * (.58 - .02 * (k % 2)), 1]]}
        for k in range(8)])
    app.call("set", values={prefix + "symmetry_x": False})
    keys("y")  # leave sculpt: commits
    after = obj()
    offset, new_width = balance(after)
    print(f"{mode}: centre offset {offset:+.4f}, width {new_width:.4f}")
    assert new_width > width * 1.01, (f"{mode} strokes changed nothing",
                                      width, new_width)
    assert new_width < 1.3 * width, (f"{mode} mirror made a stray piece",
                                     width, new_width)
    assert abs(offset - before_offset) < 0.1 * (new_width - width) + 2e-3, (
        f"{mode} mirror did not act about the object's origin",
        before_offset, offset, new_width - width)
    width, before_offset = new_width, offset
print("PASS: voxel and surface Mirror X act about an off-centre object's "
      "own origin")
