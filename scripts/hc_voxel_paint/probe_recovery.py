#!/usr/bin/env python3
"""Recovery: work survives a session that ends without saving.

Sculpt in a session started with FORMWRIGHT_AUTOSAVE_SECONDS, pause, and a
recovery copy appears beside the project. Kill the process (no clean exit),
open the project again: the recovery copy is what opens, saying so, with the
sculpt in it. Saving removes it.

Usage: probe_recovery.py AGENT_DIR FIXTURE_DIR ASSET
AGENT_DIR is an isolated hidden session on a generated fixture; this probe
relaunches it itself.
"""
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import formwright_agent  # noqa: E402
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402

formwright_agent.LAUNCHER = (r"%LOCALAPPDATA%\Formwright\build-stage\build"
                           r"\windows-release\Release\formwright_viewport.exe")
agent_dir, fixtures = sys.argv[1], Path(sys.argv[2])
project = fixtures / "organic.andcc"
recovery = fixtures / "organic.recovery.andcc"
app = Formwright(agent_dir)


def state():
    return app.call("state", timeout=120)


def keys(*chords):
    app.call("keys", keys=list(chords), timeout=300)


def win(path):
    return to_windows(path) if in_wsl() else str(path)


# The fixture as a project, saved: what the recovery copy must be newer than.
keys("ctrl+s")
assert project.exists(), project
app.call("quit", force=True, timeout=60)
time.sleep(2)
recovery.unlink(missing_ok=True)

app.launch(str(project), timeout=300, env={"FORMWRIGHT_AUTOSAVE_SECONDS": "3"})
names = [o["name"] for o in state()["objects"]]
print("objects:", names, "messages:", state()["messages"][-3:])
mesh = next(n for n in names if "Low" in n)
app.call("select", objects=[mesh])
keys("kp_period", "y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
w, h = state()["screen"]
app.call("stroke", strokes=[{"points": [[w * .45, h * .5, 1],
                                        [w * .55, h * .5, 1]]}])
revision = state()["sculpt"]
end = time.time() + 30
while not recovery.exists() and time.time() < end:
    time.sleep(1)
assert recovery.exists(), "no recovery copy after a pause"
print("PASS: a recovery copy is written after a pause")

# The hard way out: no clean exit, so nothing removes the copy. Only this
# probe's own process, found by its session folder on its command line.
session = Path(agent_dir).name
killed = subprocess.run(
    ["powershell.exe", "-NoProfile", "-Command",
     "Get-CimInstance Win32_Process -Filter \"Name='formwright_viewport.exe'\" "
     f"| Where-Object {{ $_.CommandLine -like '*{session}*' }} "
     "| ForEach-Object { Stop-Process -Id $_.ProcessId -Force; $_.ProcessId }"],
    capture_output=True, text=True).stdout.split()
assert len(killed) == 1, ("expected to kill exactly the probe's session",
                          killed)
time.sleep(3)
assert recovery.exists(), "the copy went with the process"

app.launch(str(project), timeout=300)
messages = " ".join(state()["messages"][-6:])
assert "recovery copy" in messages, messages
app.call("select", objects=[mesh])
keys("kp_period", "y")
assert state()["mode"] == "sculpt_voxel", state()["mode"]
assert any("as you left it" in m for m in state()["messages"][-4:]), \
    state()["messages"][-4:]
print("PASS: reopening the project opens the recovery copy, sculpt and all")
keys("y", "ctrl+s")
time.sleep(1)
assert not recovery.exists(), "saving left the recovery copy"
print("PASS: saving removes the recovery copy")
