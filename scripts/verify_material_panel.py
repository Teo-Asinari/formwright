#!/usr/bin/env python3
"""Exercise the Material tab of an isolated running Formwright by real mouse
and keyboard input: typed values, assigning a shared material through the
browser, an edit reaching every user, Make Single User and Rename.

Make the scene with scripts/make_bsdf_scene.py, launch
formwright_viewport --headless --agent DIR SCENE.gltf, then run
    verify_material_panel.py DIR SHOT_PREFIX
This edits that scene's materials.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
prefix = sys.argv[2]


def state():
    return app.call("state")


def controls():
    return state()["workspace"]["controls"]


def find(label, exact=True):
    for c in controls():
        if (c["label"] == label) if exact else c["label"].startswith(label):
            return c
    raise SystemExit("no control: " + label + "\n" +
                     ", ".join(c["label"] for c in controls()))


def click(c):
    x, y, w, h = c["rect"]
    s = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * s, (y + h / 2) * s], "button": "left"}])


def type_into(label, text, nth=0):
    matches = [c for c in controls() if c["label"] == label and c["kind"] == "number"]
    click(matches[nth])
    app.call("text", text=text)
    app.call("keys", keys=["enter"])


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        raise SystemExit(1)


app.call("set", values={"panel.properties": True, "panel.outliner": True,
                        "shading": "rendered"})
app.call("select", objects=["Coated"])
click(find("Material"))
app.call("wait", frames=3)
labels = [c["label"] for c in controls()]
check("1  Coated" in labels, "slot shows the imported material by name")
check("Copy" in labels and "Unlink" in labels, "a named material offers Copy and Unlink")
check(find("Transmission")["value"] == 0, "Transmission reads 0")
type_into("Transmission", "1")
app.call("wait", frames=3)
check(find("Transmission")["value"] == 1, "typing sets Transmission to 1")
type_into("IOR", "1.33")
check(abs(find("IOR")["value"] - 1.33) < 1e-4, "IOR typed")
app.call("screenshot", path=prefix + "coated_glass.png")

# Share it: give Velvet the Coated material through the browser.
app.call("select", objects=["Velvet"])
app.call("wait", frames=2)
click(find("Velvet"))  # the browse button shows the slot's material name
app.call("wait", frames=2)
click(find("Coated", exact=False))
app.call("wait", frames=3)
check(find("Single User (2 users)", exact=False)["enabled"], "Coated now has 2 users")
check(find("Transmission")["value"] == 1, "Velvet shows Coated's values")
# An edit reaches both users.
type_into("Roughness", "0.3")
app.call("select", objects=["Coated"])
app.call("wait", frames=3)
check(abs(find("Roughness")["value"] - 0.3) < 1e-4, "an edit to Velvet's slot reached Coated")
# Make single user, then rename it.
app.call("select", objects=["Velvet"])
app.call("wait", frames=2)
click(find("Single User", exact=False))
app.call("wait", frames=3)
check(any(c["label"].startswith("1  Coated.001") for c in controls()), "single user copy is Coated.001")
click(find("Rename"))
app.call("keys", keys=["ctrl+u"])
app.call("text", text="Glazed")
app.call("keys", keys=["enter"])
app.call("wait", frames=3)
check(any(c["label"] == "1  Glazed" for c in controls()), "renamed to Glazed")
type_into("Transmission", "0")
app.call("select", objects=["Coated"])
app.call("wait", frames=3)
check(find("Transmission")["value"] == 1, "the copy no longer reaches Coated")
app.call("set", values={"shading": "path_traced", "render.viewport_samples": "128"})
app.call("wait", frames=500)
app.call("screenshot", path=prefix + "materials_traced.png")
print("material panel checks passed")
