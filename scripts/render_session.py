#!/usr/bin/env python3
"""Renders a recorded session (F10) as a smooth video.

    render_session.py SESSION [-o demo.mp4] [--fps 30] [--width 1920]

SESSION is a session-<date>_<time>.jsonl.zst (or the uncompressed .jsonl of
one still recording) from a project's .formwright-rec folder; the snapshot
it names, beside it, is what it starts from. A headless Formwright opens
the snapshot, enters the session's mode on its object and captures every
frame at a fixed rate (the agent's `record` with `fps`), while this script
plays the session back:

- strokes go through the agent's `stroke`, with the brush, material and
  camera each was made with, at their recorded speed;
- the camera moves between strokes follow the recorded orbit, smoothed
  from its ten samples a second to one pose a frame (`glide` with poses);
- pauses are shortened to --max-pause seconds;
- undo and redo are pressed as recorded.

Each frame stands for 1/fps of the video however long it took to draw, so
the result plays smoothly on any machine. ffmpeg then encodes the frames.

From WSL it drives the installed Windows build (as formwright_agent.py
does); --exe runs a local build instead, such as a Linux one.
"""

import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from formwright_agent import Formwright, in_wsl, to_windows  # noqa: E402


def load_session(path):
    data = Path(path).read_bytes()
    if str(path).endswith(".zst"):
        try:
            import zstandard
        except ImportError:
            sys.exit("reading .zst sessions needs: pip install zstandard")
        data = zstandard.ZstdDecompressor().stream_reader(data).read()
    events = [json.loads(line) for line in data.decode().splitlines()
              if line.strip()]
    if not events or events[0].get("type") != "session":
        sys.exit(f"{path}: not a Formwright session")
    return events


# --- the camera ------------------------------------------------------------

def pose_of(camera):
    t = camera["target"]
    return [t[0], t[1], t[2], camera["yaw"], camera["pitch"],
            camera["distance"]]


def unwrap_yaw(poses):
    """Keeps yaw continuous, so a path never spins the long way round."""
    for a, b in zip(poses, poses[1:]):
        while b[3] - a[3] > math.pi:
            b[3] -= 2 * math.pi
        while b[3] - a[3] < -math.pi:
            b[3] += 2 * math.pi
    return poses


def catmull_rom(p0, p1, p2, p3, u):
    return [0.5 * (2 * b + (-a + c) * u + (2 * a - 5 * b + 4 * c - d) * u * u
                   + (-a + 3 * b - 3 * c + d) * u ** 3)
            for a, b, c, d in zip(p0, p1, p2, p3)]


def camera_path(keys, fps):
    """Poses one a frame through timed keys [(t, pose)], on a Catmull-Rom
    curve: smooth through every recorded sample, so the orbit keeps its
    shape without the steps of ten samples a second."""
    times = [t for t, _ in keys]
    poses = unwrap_yaw([list(p) for _, p in keys])
    frames = max(1, round((times[-1] - times[0]) * fps))
    out, seg = [], 0
    for f in range(1, frames + 1):
        t = times[0] + (times[-1] - times[0]) * f / frames
        while seg < len(times) - 2 and t > times[seg + 1]:
            seg += 1
        span = max(times[seg + 1] - times[seg], 1e-6)
        u = min(max((t - times[seg]) / span, 0.0), 1.0)
        p0 = poses[max(seg - 1, 0)]
        p3 = poses[min(seg + 2, len(poses) - 1)]
        out.append(catmull_rom(p0, poses[seg], poses[seg + 1], p3, u))
    return out


def close(a, b):
    return all(abs(x - y) < 1e-4 for x, y in zip(a, b))


# --- the timeline ----------------------------------------------------------

def plan(events, max_pause, orbit_gap=0.5):
    """The session as steps: ("wait", seconds), ("orbit", keys),
    ("stroke", event), ("keys", [chord]). Camera events closer than
    orbit_gap seconds are one orbit."""
    steps, clock, orbit = [], None, []

    def pause_until(t):
        nonlocal clock
        if clock is not None and t - clock > 0:
            steps.append(("wait", min(t - clock, max_pause)))
        clock = t

    def flush():
        if len(orbit) > 1:
            steps.append(("orbit", list(orbit)))
        orbit.clear()

    for e in events[1:]:
        kind, t = e["type"], e.get("t", 0.0)
        if kind == "camera":
            if orbit and t - orbit[-1][0] > orbit_gap:
                flush()
            if not orbit:
                # Camera events come at most ten a second, so the move began
                # about a tenth of a second before the first: from the view
                # of that moment.
                pause_until(t - 0.1)
                orbit.append((t - 0.1, None))
            else:
                clock = t
            orbit.append((t, pose_of(e["camera"])))
            continue
        flush()
        if kind == "stroke":
            pause_until(t)
            steps.append(("stroke", e))
            clock = t + e.get("duration", 0.0)
        elif kind == "action" and e["action"] in ("undo", "redo"):
            pause_until(t)
            steps.append(("keys", ["ctrl+z" if e["action"] == "undo"
                                   else "ctrl+shift+z"]))
    flush()
    return steps


def find_ffmpeg():
    """An ffmpeg that has libx264: the first on PATH may not (Anaconda's
    lacks it)."""
    seen = []
    for d in os.environ.get("PATH", "").split(os.pathsep) + ["/usr/bin"]:
        exe = shutil.which("ffmpeg", path=d)
        if not exe or exe in seen:
            continue
        seen.append(exe)
        out = subprocess.run([exe, "-hide_banner", "-encoders"],
                             capture_output=True, text=True).stdout
        if "libx264" in out:
            return exe
    sys.exit("no ffmpeg with libx264 found")


def run(args):
    session = Path(args.session).resolve()
    events = load_session(session)
    head = events[0]
    snapshot = session.parent / head["snapshot"]
    if not snapshot.exists():
        sys.exit(f"the session's snapshot is missing: {snapshot}")
    view_w, view_h = head["view"]
    width = args.width - args.width % 2
    height = round(width * view_h / view_w / 2) * 2
    mode = next((e["mode"] for e in events if e["type"] == "mode"), "object")
    if mode not in ("sculpt_voxel", "sculpt_surface", "paint"):
        sys.exit(f"the session starts in {mode}: only sculpt and paint "
                 "sessions are rendered")

    out = Path(args.output).resolve()
    agent_dir = Path(tempfile.mkdtemp(prefix="fw-render-"))
    if in_wsl() and not args.exe:
        # The Windows build must reach the folders: put them under its
        # LOCALAPPDATA, beside the usual agent folders.
        base = Formwright(headless=True).dir.parent
        agent_dir = base / f"render-{time.strftime('%Y%m%d-%H%M%S')}"
        agent_dir.mkdir(parents=True)
    frames_dir = agent_dir / "frames"
    g = Formwright(directory=agent_dir, headless=True)
    env = {"FORMWRIGHT_HEADLESS_SIZE": f"{width}x{height}"}
    print(f"opening {snapshot.name} headless at {width}x{height}")
    if args.exe:
        proc = subprocess.Popen(
            [args.exe, "--headless", "--agent", str(agent_dir),
             str(snapshot)], env={**os.environ, **env},
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        g.call("ping", timeout=600)
    else:
        proc = None
        g.launch(snapshot, env=env)
    try:
        # By name: the session's outliner indices shift once an object
        # before it is deleted for good.
        first = next(e for e in events if e["type"] == "stroke")
        g.call("select", objects=[first["object"]])
        if mode == "paint":
            g.call("command", name="mode.paint")
        else:
            g.call("set", values={
                "sculpt.voxel_default": mode == "sculpt_voxel"})
            g.call("command", name="mode.sculpt")
        if args.shading:
            g.call("set", values={"shading": args.shading})
        g.call("wait", frames=10)

        steps = plan(events, args.max_pause)
        strokes = [s for s in steps if s[0] == "stroke"]
        if not strokes:
            sys.exit("the session has no strokes")
        # Start on the first stroke's view; a lead-in shows the model still.
        view = pose_of(strokes[0][1]["camera"])
        g.call("set", values={"camera.target": view[:3],
                              "camera.yaw": view[3],
                              "camera.pitch": view[4],
                              "camera.distance": view[5]})
        g.call("wait", frames=3)
        rec_path = to_windows(frames_dir) if in_wsl() and not args.exe \
            else str(frames_dir)
        g.call("record", path=rec_path, fps=args.fps)
        g.call("wait", frames=round(args.lead * args.fps))
        done = 0
        log = open(args.log, "w") if args.log else None
        for kind, what in steps:
            if log:
                lines = (frames_dir / "frames.txt").read_text().count("\n") \
                    if (frames_dir / "frames.txt").exists() else -1
                log.write(f"{time.monotonic():.2f} frame~{lines} {kind} "
                          f"{what.get('t') if kind == 'stroke' else ''}\n")
                log.flush()
            if kind == "wait":
                n = round(what * args.fps)
                if n > 0:
                    g.call("wait", frames=n)
            elif kind == "orbit":
                keys = [(t, p if p is not None else view) for t, p in what]
                poses = camera_path(keys, args.fps)
                g.call("glide", poses=poses)
                view = poses[-1]
            elif kind == "keys":
                g.call("keys", keys=what)
            elif kind == "stroke":
                camera = what["camera"]
                target = pose_of(camera)
                if not close(view, target):
                    # The view the stroke was made from, eased into rather
                    # than cut to.
                    g.call("glide", frames=max(1, round(0.3 * args.fps)),
                           target=target[:3], yaw=target[3],
                           pitch=target[4], distance=target[5])
                g.call("stroke", speed=1.0, protect=False, strokes=[{
                    "samples": what["samples"], "camera": camera,
                    "brush": what["brush"], "mode": what["mode"],
                    "object": what["object"]}])
                view = target
                done += 1
                print(f"\rstroke {done}/{len(strokes)}", end="", flush=True)
        print()
        g.call("wait", frames=round(args.tail * args.fps))
        result = g.call("record", stop=True)
        print(f"{result['frames']} frames")
    finally:
        try:
            g.call("quit", force=True, timeout=30)
        except Exception:
            pass
        if proc:
            proc.wait(timeout=60)

    frames_local = frames_dir
    first = sorted(frames_local.glob("frame_*.png"))
    if not first:
        sys.exit(f"no frames in {frames_local}")
    pattern = first[0].name[:6] + "%0" + str(len(first[0].stem) - 6) + "d.png"
    start = int(first[0].stem[6:])
    subprocess.run([find_ffmpeg(), "-v", "error", "-y", "-framerate",
                    str(args.fps), "-start_number", str(start), "-i",
                    str(frames_local / pattern), "-c:v", "libx264", "-crf",
                    str(args.crf), "-preset", "slow", "-pix_fmt", "yuv420p",
                    "-movflags", "+faststart", str(out)], check=True)
    if not args.keep_frames:
        shutil.rmtree(agent_dir, ignore_errors=True)
    print(f"wrote {out}")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("session")
    p.add_argument("-o", "--output", default="session.mp4")
    p.add_argument("--fps", type=int, default=30)
    p.add_argument("--width", type=int, default=1920,
                   help="video width; the height keeps the session's shape")
    p.add_argument("--max-pause", type=float, default=0.6,
                   help="longest pause kept between steps, in seconds")
    p.add_argument("--lead", type=float, default=0.5,
                   help="seconds of the untouched model first")
    p.add_argument("--tail", type=float, default=1.5,
                   help="seconds of the result at the end")
    p.add_argument("--shading", choices=["solid", "material", "rendered",
                                         "path traced"],
                   help="viewport shading (default: the snapshot's)")
    p.add_argument("--crf", type=int, default=18)
    p.add_argument("--exe", help="a local formwright_viewport to run")
    p.add_argument("--keep-frames", action="store_true")
    p.add_argument("--log", help="write each step, with the frame it began "
                   "on, to this file")
    run(p.parse_args())


if __name__ == "__main__":
    main()
