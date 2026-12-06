"""Shared helpers for the paint hill-climb probes (docs/PAINT_HILLCLIMB.md).

Each probe takes AGENT_DIR FIXTURE_DIR ASSET: an isolated hidden session that
opened FIXTURE_DIR/ASSET.obj. Probes drive the UI by clicking controls.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from formwright_agent import Formwright  # noqa: E402

app = Formwright(sys.argv[1])
fixture_dir = Path(sys.argv[2])
asset = sys.argv[3] if len(sys.argv) > 3 else "organic"


def state():
    return app.call("state", timeout=180)


def controls():
    return state()["workspace"]["controls"]


def control(label, nth=0):
    found = [c for c in controls() if c["label"] == label]
    assert len(found) > nth, (label, sorted({c["label"] for c in controls()}))
    return found[nth]


def click(label, nth=0):
    c = control(label, nth)
    x, y, w, h = c["rect"]
    scale = state()["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                          (y + h / 2) * scale]}])
    app.call("wait", frames=2)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def enter_paint():
    low = next(o["name"] for o in state()["objects"] if "Low" in o["name"])
    app.call("set", values={"panel.world_editor": False,
                            "panel.properties": True})
    app.call("select", objects=[low])
    keys("kp_period", "p")
    s = state()
    assert s["mode"] == "paint", s["mode"]
    return low


def stroke():
    s = state()
    w, h = s["screen"] if "screen" in s else (1600, 1000)
    cx, cy = w * 0.62, h * 0.5
    app.call("stroke", strokes=[{"points": [[cx - 60, cy, 1], [cx + 60, cy, 1],
                                            [cx + 60, cy + 40, 1]]}])
    app.call("wait", frames=3)


def export(low):
    pattern = f"{asset}_{low}_*.png"
    for p in fixture_dir.glob(pattern):
        p.unlink()
    keys("ctrl+shift+s")
    for _ in range(600):
        if state()["messages"][-1].startswith(("Exported", "Export failed",
                                               "Nothing painted")):
            break
        app.call("wait", frames=5)
    return {p.name: read_png(p) for p in fixture_dir.glob(pattern)}


def read_png(path):
    image = Image.open(path)
    data = np.asarray(image).astype(np.float64)
    return data / (65535.0 if image.mode.startswith("I;16") else 255.0)


def channel_map(files, word):
    found = [v for k, v in files.items() if word in k.lower()]
    assert found, (word, sorted(files))
    m = found[0]
    return m[..., 0] if m.ndim == 3 else m
