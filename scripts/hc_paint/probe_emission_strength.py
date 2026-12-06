#!/usr/bin/env python3
"""Step 8: editing the Emissive channel shows the painted object's Emission
strength in Properties > Tool; setting it there is the material's value
(the one the Material tab shows, and the viewport and glTF scale painted
emission by)."""
from common import app, click, control, controls, enter_paint, keys, state

enter_paint()
click("Tool")
assert not [c for c in controls() if c["label"] == "Material strength"]
click("Emissive")
control("Material strength")
click("Material strength")
app.call("text", text="4")
keys("enter")
app.call("wait", frames=2)
assert abs(control("Material strength")["value"] - 4) < 1e-4
# The Material tab shows the same material value.
click("Material")
found = [c for c in controls() if c["label"] == "Emission Strength"]
for _ in range(12):
    if found:
        break
    app.call("mouse", actions=[{"wheel": [1450, 600], "amount": -3}])
    app.call("wait", frames=2)
    found = [c for c in controls() if c["label"] == "Emission Strength"]
assert found and abs(found[0]["value"] - 4) < 1e-4, found
print("PASS: Material strength from the Tool tab while painting emissive; it "
      "is the material's own value")
