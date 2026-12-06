"""Bake through the Properties Bake tab, as a user does: Ctrl+Alt+B opens
it on the selected low-poly, the big button bakes, and the tab reports.
Shared by the verify_*.py scripts that need a bake."""
import time


def controls(app):
    s = app.call("state", timeout=120)
    return s, {c["label"]: c for c in s["workspace"]["controls"]}


def click(app, label):
    s, found = controls(app)
    c = found.get(label) or next(
        (v for k, v in found.items() if k.startswith(label)), None)
    assert c is not None, (label, sorted(found))
    x, y, w, h = c["rect"]
    scale = s["ui_scale"]
    app.call("mouse", actions=[{"click": [(x + w / 2) * scale,
                                          (y + h / 2) * scale]}])
    app.call("wait", frames=2)


def open_tab(app):
    app.call("set", values={"panel.properties": True})
    app.call("keys", keys=["ctrl+alt+b"])
    s = app.call("state", timeout=120)
    assert s["workspace"]["tab"] == 6, ("Ctrl+Alt+B did not open Bake",
                                        s["workspace"]["tab"])
    return s


def wait_done(app, timeout=300):
    end = time.time() + timeout
    while time.time() < end:
        app.call("wait", frames=5)
        bake = app.call("state", timeout=120)["bake"]
        if not bake["running"]:
            return bake
    raise TimeoutError("bake still running")


def bake(app):
    """Open the tab and bake with its current settings, leaving Properties
    shown or hidden as it was."""
    shown = app.call("state", timeout=120)["panels"].get("properties", True)
    open_tab(app)
    click(app, "Bake ")
    result = wait_done(app)
    app.call("set", values={"panel.properties": shown})
    return result
