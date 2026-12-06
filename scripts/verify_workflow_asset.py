#!/usr/bin/env python3
"""F1 asset loop: high-to-low bake -> layered paint -> save -> PNG export ->
reopen, on a benchmark from make_workflow_fixtures.py.

Usage: verify_workflow_asset.py AGENT_DIR FIXTURE_DIR organic|hard-surface

AGENT_DIR is an isolated hidden session that opened FIXTURE_DIR/<asset>.obj
(formwright_agent.Formwright.launch). The script changes, saves, exports and
reopens that disposable project; never point it at a working session.
Exported PNGs are read back and checked against the in-session bake and
against the normal-map convention (OpenGL, Y+), then re-exported after the
project is reopened and compared byte for byte.
"""
import hashlib
import math
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image

import bake_flow  # noqa: E402
from formwright_agent import Formwright, in_wsl, to_windows

agent_dir, fixture_dir, asset = sys.argv[1], Path(sys.argv[2]), sys.argv[3]
app = Formwright(agent_dir)
low, high = {"organic": ("Organic_Low", "Organic_High"),
             "hard-surface": ("Hard_Low", "Hard_High")}[asset]
stem = asset  # the project is <asset>.andcc beside the OBJ
evidence = fixture_dir / f"evidence-{asset}"
evidence.mkdir(exist_ok=True)


def win(path):
    return to_windows(path) if in_wsl() else str(path)


def state():
    return app.call("state", timeout=180)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def layer_names(snapshot):
    return [(l["name"], l["blend"], round(l["opacity"], 4), l["visible"])
            for l in snapshot["layers"]]


def exported():
    return {p.name: p for p in fixture_dir.glob(f"{stem}_{low}_*.png")}


def read_png(path):
    # PIL reads 16-bit RGB(A) PNGs as 8-bit; that precision suffices here.
    image = Image.open(path)
    data = np.asarray(image).astype(np.float64)
    return data / (65535.0 if image.mode.startswith("I;16") else 255.0)


def at_uv(image, u, v):
    # PNG rows are top-down; row 0 of a paint map is v = 0.
    h, w = image.shape[:2]
    x = min(w - 1, int(u * w))
    y = min(h - 1, int(v * h))
    return image[h - 1 - y, x]


def enter_paint():
    app.call("select", objects=[low])
    keys("p")
    snapshot = state()
    assert snapshot["mode"].lower().startswith("paint"), snapshot["mode"]
    return snapshot


def export_all(tag):
    for path in exported().values():
        path.unlink()
    keys("ctrl+shift+s")
    # The export runs on a worker; it is done when it says so.
    for _ in range(600):
        if state()["messages"][-1].startswith(("Exported", "Export failed",
                                               "Nothing painted")):
            break
        app.call("wait", frames=5)
    files = exported()
    assert files, ("export wrote nothing", state()["messages"][-5:])
    kept = {}
    for name, path in files.items():
        target = evidence / f"{tag}-{name}"
        shutil.copyfile(path, target)
        kept[name] = target
    return kept


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


# --- bake from the high-poly ---------------------------------------------
app.call("set", values={"panel.world_editor": False,
                        "panel.properties": False, "panel.tools": False})
app.call("select", objects=[low])
keys("kp_period")
enter_paint()
bake_flow.bake(app)
baked = state()
bake = baked["paint_bake"]
assert bake["current"] and bake["source"] >= 0, bake
assert baked["objects"][bake["source"]]["name"] == high, bake["source"]
assert any(l["name"] == "Baked details" for l in baked["layers"]), \
    layer_names(baked)
coverage = bake["maps"]["coverage"]["samples"]
covered = sum(coverage[i * 4] > .9 for i in range(8))
assert covered >= (8 if asset == "organic" else 2), coverage

# --- layered paint: a stroke on its own layer ----------------------------
keys("ctrl+n")
width, height = baked["screen"]
cx, cy = width / 2, height / 2
app.call("stroke", strokes=[{"points": [[cx - 60, cy, 1], [cx + 60, cy, 1],
                                        [cx + 60, cy + 30, 1]]}])
painted = state()
# The high-poly encloses the low-poly; Paint mode must not let it swallow
# the stroke in the brush visibility prepass.
assert not any("painted nothing" in m for m in painted["messages"][-4:]), \
    painted["messages"][-4:]
assert len(painted["layers"]) == len(baked["layers"]) + 1, layer_names(painted)
assert painted["paint_bake"]["undo_count"] > bake["undo_count"]
app.call("screenshot", path=win(evidence / "painted.png"))
# The stroke must show where it was drawn: the high-poly that encloses the
# low-poly is set aside in Paint mode, on screen as well as for the brush.
shot = np.asarray(Image.open(evidence / "painted.png").convert("RGB"))
shot = shot.astype(int)
sy, sx = shot.shape[0] / height, shot.shape[1] / width
window = shot[int((cy - 40) * sy):int((cy + 70) * sy),
              int((cx - 90) * sx):int((cx + 90) * sx)]
red = (window[..., 0] > window[..., 1] + 60) & \
    (window[..., 0] > window[..., 2] + 60)
assert red.sum() > 500, ("the stroke is not visible on screen", red.sum())

# --- save and export -----------------------------------------------------
keys("ctrl+s")
first = export_all("first")
names = sorted(first)
print("exported:", ", ".join(names))
normal_name = f"{stem}_{low}_normal.png"
assert normal_name in first, names
normal = read_png(first[normal_name])
base_name = next(n for n in names if "base" in n.lower() or "color" in n.lower())

# The exported normal is the flattened stack: base + baked details. Where the
# bake covered the surface it must match the in-session tangent-space map.
samples = bake["maps"]["normal"]["samples"]
worst = 0.0
index = 0
for row in (.25, .75):
    for column in (.125, .375, .625, .875):
        if coverage[index * 4] > .9:
            expect = samples[index * 4:index * 4 + 3]
            got = at_uv(normal, column, row)[:3]
            worst = max(worst, max(abs(a - b) for a, b in zip(got, expect)))
        index += 1
assert worst < .03, ("exported normal differs from the bake", worst)

# Tangent-space convention: decode, blue points out of the surface.
covered_pixels = normal[..., 2] > .55
decoded = normal[..., :3] * 2 - 1
lengths = np.linalg.norm(decoded[covered_pixels], axis=1)
assert covered_pixels.mean() > .3, covered_pixels.mean()
assert abs(np.median(lengths) - 1) < .05, np.median(lengths)

if asset == "organic":
    # The high-poly adds detail * sin^3(theta) * cos(5 phi) radially, with
    # u = .02 + .96 phi / tau. At the equator a positive slope along +u must
    # tilt the normal toward -U (red < .5) under the OpenGL convention, and
    # vice versa: the bump peaks at phi = 0 and falls toward phi = pi/5.
    def u_of(phi):
        return .02 + .96 * phi / math.tau

    v_equator = .02 + .96 * .5
    falling = [at_uv(normal, u_of(math.pi / 10 + k * 2 * math.pi / 5),
                     v_equator)[0] for k in range(5)]
    rising = [at_uv(normal, u_of(3 * math.pi / 10 + k * 2 * math.pi / 5),
                    v_equator)[0] for k in range(5)]
    print("organic red where height falls along +u:", np.round(falling, 3))
    print("organic red where height rises along +u:", np.round(rising, 3))
    assert min(falling) > .5 and max(rising) < .5, (
        "tangent-space X does not follow the high-poly slope",
        falling, rising)
    # Green: the bump's slope along +v (theta) is 3 detail sin^2 cos(theta)
    # cos(5 phi), so a peak tilts toward -V above the equator and +V below.
    # Compared against the neighbouring trough, which cancels the low-poly's
    # own faceting.
    for theta, sign in ((math.pi / 4, -1), (3 * math.pi / 4, 1)):
        v_row = .02 + .96 * theta / math.pi
        for k in range(1, 5):
            peak = at_uv(normal, u_of(2 * math.pi * k / 5), v_row)[1]
            trough = at_uv(normal, u_of(2 * math.pi * k / 5 + math.pi / 5),
                           v_row)[1]
            assert sign * (peak - trough) > .01, (
                "tangent-space Y does not follow OpenGL Y+", theta, k,
                peak, trough)

base = np.asarray(Image.open(first[base_name]).convert("RGB")).astype(int)
# The default brush is swatch 2, sRGB (196, 68, 62); base colour exports
# sRGB-encoded exactly as painted, so the stroke's core is that colour.
stroke = (np.abs(base - [196, 68, 62]) <= 2).all(axis=2)
assert stroke.sum() > 1000, ("the painted stroke is missing from export",
                             stroke.sum())

# --- reopen the saved project --------------------------------------------
project = fixture_dir / f"{stem}.andcc"
assert project.exists(), project
saved = state()
before_layers = layer_names(saved)
app.call("open", path=win(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
reopened = enter_paint()
assert layer_names(reopened) == before_layers, (
    "reopened layer stack differs", before_layers, layer_names(reopened))
second = export_all("reopened")
assert sorted(second) == names, (names, sorted(second))
changed = [n for n in names if digest(first[n]) != digest(second[n])]
assert not changed, ("reopened project exports different pixels", changed)

# --- the reopened bake must still follow its high-poly -------------------
# A source move after reopening must refresh the derived Baked details layer,
# not leave the saved one standing while the source is forgotten.
reopened_bake = state()["paint_bake"]
keys("tab")
app.call("select", objects=[high])
keys("g", "z", "0", ".", "0", "2", "enter")
enter_paint()
keys("ctrl+g")
moved = state()["paint_bake"]
print("after reopen: source", reopened_bake["source"], "->", moved["source"],
      "generation", reopened_bake["generation"], "->", moved["generation"])
assert moved["source"] >= 0, ("bake source was not kept with the project",
                              moved["source"])
assert moved["generation"] > reopened_bake["generation"], moved
assert any(l["name"] == "Baked details" for l in state()["layers"])
third = export_all("moved-source")
height_name = f"{stem}_{low}_height.png"
assert digest(third[height_name]) != digest(first[height_name]), \
    "moving the high-poly after reopen left the baked height unchanged"
print(f"PASS {asset}: high-to-low bake, layered paint, save, PNG export "
      "(normal convention and bake agreement), reopen with identical "
      "export, and source tracking after reopen")
