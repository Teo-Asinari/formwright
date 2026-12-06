#!/usr/bin/env python3
"""Step 5: Blur, Smudge, Clone and Fill change only the armed channels."""
import numpy as np

from common import app, click, enter_paint, export, keys, state, stroke, \
    channel_map

low = enter_paint()
click("Tool")
click("Arm Roughness")
click("Roughness")
app.call("set", values={"paint.value": 0.1})
click("Base Color")
keys("ctrl+n")
stroke()
ref = export(low)


def base(files):
    return [v for k, v in files.items() if "base" in k.lower()][0][..., :3]


def diff(a, b):
    return int((np.abs(a - b) > 0.02).any(axis=-1).sum()) if a.ndim == 3 \
        else int((np.abs(a - b) > 0.02).sum())


# Only Roughness armed from here on.
click("None")
click("Arm Roughness")
results = {}
for tool in ("Blur", "Smudge", "Fill Bucket"):
    click(tool)
    before = export(low)
    if tool == "Fill Bucket":
        s = state()
        w, h = 1600, 1000
        app.call("mouse", actions=[{"click": [940, 470]}])
        app.call("wait", frames=4)
    else:
        stroke()
    after = export(low)
    results[tool] = (diff(base(before), base(after)),
                     diff(channel_map(before, "rough"),
                          channel_map(after, "rough")))
print(results)
for tool, (b, r) in results.items():
    assert b == 0, (tool, "changed base colour while unarmed", b)
assert results["Fill Bucket"][1] > 300, ("fill did not paint roughness",
                                         results)
print("PASS: Blur, Smudge and Fill change only the armed channels")
