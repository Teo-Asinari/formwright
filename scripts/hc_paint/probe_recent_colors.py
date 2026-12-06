#!/usr/bin/env python3
"""Step 6: the last colours painted with appear as swatches under the colour
row, newest first; a click brings one back; they survive save and reopen."""
from common import app, click, control, controls, enter_paint, fixture_dir, \
    keys, state, stroke, asset
from formwright_agent import in_wsl, to_windows  # noqa: E402  (path set by common)

A, B = [0.1, 0.5, 0.9], [0.9, 0.8, 0.1]


def colour():
    return app.call("get", names=["paint.color"])["paint.color"]


def close(a, b):
    return all(abs(x - y) < 0.01 for x, y in zip(a, b))


enter_paint()
click("Tool")
assert not [c for c in controls() if c["label"].startswith("Recent ")]
app.call("set", values={"paint.color": A})
stroke()
app.call("set", values={"paint.color": B})
stroke()
stroke()  # the same colour again is not a second swatch
recent = [c["label"] for c in controls() if c["label"].startswith("Recent ")]
assert recent == ["Recent 1", "Recent 2"], recent
click("Recent 2")
assert close(colour(), A), colour()

# Save, reopen: still there.
keys("ctrl+s")
app.call("wait", frames=30)
project = fixture_dir / f"{asset}.andcc"
assert project.exists(), project
app.call("open", path=to_windows(project) if in_wsl() else str(project),
         force=True, timeout=300)
app.call("ping", timeout=300)
enter_paint()
click("Tool")
recent = [c["label"] for c in controls() if c["label"].startswith("Recent ")]
assert recent == ["Recent 1", "Recent 2"], ("lost on reopen", recent)
click("Recent 1")
assert close(colour(), B), colour()
print("PASS: recent colours, newest first, click to reuse, kept in the project")
