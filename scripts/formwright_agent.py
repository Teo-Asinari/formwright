#!/usr/bin/env python3
"""Drives a running Formwright through its agent inbox (src/viewport_agent.cpp,
docs/AGENT_DRIVEN_WORKFLOW.md).

    formwright_agent.py [--headless | --dir DIR] METHOD [JSON]
    formwright_agent.py [--headless] launch [PROJECT] [--windowed]

    formwright_agent.py methods
    formwright_agent.py keys '{"keys": ["tab", "ctrl+s"]}'
    formwright_agent.py --headless screenshot

From WSL it finds the Windows instance's inbox under %LOCALAPPDATA% and turns
Windows paths in replies into WSL ones (as "wsl_path"). As a module:

    from formwright_agent import Formwright
    g = Formwright(headless=True)
    g.call("set", values={"shading": "material"})
"""

import argparse
import json
import os
import subprocess
import sys
import time
import uuid
from pathlib import Path

LAUNCHER = r"%USERPROFILE%\Formwright\bin\formwright_viewport.exe"


def in_wsl():
    try:
        return "microsoft" in Path("/proc/version").read_text().lower()
    except OSError:
        return False


def windows_env(name):
    out = subprocess.run(["cmd.exe", "/c", "echo %" + name + "%"],
                         capture_output=True, text=True,
                         cwd="/mnt/c").stdout
    return out.strip()


def to_wsl(path):
    return subprocess.run(["wslpath", "-u", path], capture_output=True,
                          text=True).stdout.strip()


def to_windows(path):
    return subprocess.run(["wslpath", "-w", str(path)], capture_output=True,
                          text=True).stdout.strip()


def default_dir(headless):
    name = "agent-headless" if headless else "agent"
    if "FORMWRIGHT_AGENT_DIR" in os.environ:
        return Path(os.environ["FORMWRIGHT_AGENT_DIR"])
    if in_wsl():
        return Path(to_wsl(windows_env("LOCALAPPDATA"))) / "Formwright" / name
    if os.name == "nt":
        return Path(os.environ["LOCALAPPDATA"]) / "Formwright" / name
    return Path.home() / ".config" / "formwright" / name


class Formwright:
    def __init__(self, directory=None, headless=False):
        self.dir = Path(directory) if directory else default_dir(headless)
        self.headless = headless

    def call(self, method, timeout=300.0, **args):
        """Sends one request and returns its result; raises on an error."""
        reply = self.request(method, timeout, **args)
        if not reply.get("ok"):
            raise RuntimeError(f"{method}: {reply.get('error')}")
        return reply.get("result", {})

    def request(self, method, timeout=300.0, **args):
        inbox, outbox = self.dir / "inbox", self.dir / "outbox"
        inbox.mkdir(parents=True, exist_ok=True)
        outbox.mkdir(parents=True, exist_ok=True)
        rid = time.strftime("%Y%m%d-%H%M%S-") + uuid.uuid4().hex[:6]
        body = {"version": 1, "method": method, **args}
        partial = inbox / (rid + ".partial")
        partial.write_text(json.dumps(body))
        partial.rename(inbox / (rid + ".json"))
        answer = outbox / (rid + ".json")
        deadline = time.monotonic() + timeout
        while not answer.exists():
            if time.monotonic() > deadline:
                raise TimeoutError(
                    f"no reply to {method} in {timeout:.0f} s from {self.dir}"
                    " -- is Formwright running?")
            time.sleep(0.03)
        reply = json.loads(answer.read_text())
        answer.unlink()
        if in_wsl():
            add_wsl_paths(reply.get("result"))
        return reply

    def launch(self, project=None, windowed=False, timeout=600.0, env=None):
        """Starts the installed build and waits until it answers; `env`
        adds environment variables, such as FORMWRIGHT_REPLAY."""
        args = [] if windowed else ["--headless"]
        if self.dir != default_dir(self.headless):
            args += ["--agent", to_windows(self.dir) if in_wsl() else
                     str(self.dir)]
        if project:
            args.append(to_windows(project) if in_wsl() else str(project))
        # One string with each argument in double quotes: Start-Process
        # joins an array unquoted, which splits paths with spaces.
        quoted = " ".join('"' + a + '"' for a in args).replace("'", "''")
        sets = "".join(f"$env:{k}='{str(v).replace(chr(39), chr(39) * 2)}'; "
                       for k, v in (env or {}).items())
        script = (sets + f"$exe = [Environment]::ExpandEnvironmentVariables("
                  f"'{LAUNCHER}'); Start-Process -FilePath $exe "
                  f"-WorkingDirectory (Split-Path $exe)"
                  + (f" -ArgumentList '{quoted}'" if args else ""))
        subprocess.run(["powershell.exe", "-NoProfile", "-Command", script],
                       check=True, cwd="/mnt/c")
        return self.call("ping", timeout=timeout)


def add_wsl_paths(result):
    if isinstance(result, dict):
        path = result.get("path")
        if isinstance(path, str) and ":\\" in path:
            result["wsl_path"] = to_wsl(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--dir", help="the agent folder (--agent DIR)")
    parser.add_argument("--headless", action="store_true",
                        help="the headless instance's folder")
    parser.add_argument("--timeout", type=float, default=300.0)
    parser.add_argument("method")
    parser.add_argument("args", nargs="*")
    parser.add_argument("--windowed", action="store_true",
                        help="launch: show the window")
    ns = parser.parse_intermixed_args()
    g = Formwright(ns.dir, ns.headless)
    if ns.method == "launch":
        result = g.launch(ns.args[0] if ns.args else None, ns.windowed)
        print(json.dumps(result, indent=2))
        return 0
    args = json.loads(ns.args[0]) if ns.args else {}
    reply = g.request(ns.method, ns.timeout, **args)
    print(json.dumps(reply, indent=2))
    return 0 if reply.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
