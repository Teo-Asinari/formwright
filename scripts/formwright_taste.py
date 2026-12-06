#!/usr/bin/env python3
"""The evidence a taste profile is written from (docs/AGENT_DRIVEN_WORKFLOW.md,
phase 4): what a project's contribution log says about the hand's choices,
the agent's proposals, and how the hand corrected them.

    formwright_taste.py PROJECT.andcc [MORE.andcc ...] [--session ID] [--last N]

Reads <project>.contrib.jsonl beside each project and prints markdown: the
sessions covered, the hand's strokes by mode and brush with their sizes, the
named actions it chose, the settings the agent set, each proposal and its
outcome, and the corrections that followed a keep. It reports; the profile
itself (<project>.taste.md, and the shared one) is written from it.
"""

import argparse
import json
import statistics
import sys
from collections import Counter, defaultdict
from pathlib import Path

# include/dcc/surface_sculpt.hpp, src/viewport_app.hpp
SURFACE_BRUSHES = [
    "Draw", "Clay", "Clay Strips", "Smooth", "Flatten", "Inflate", "Crease",
    "Grab", "Snake Hook", "Mask", "Pose", "Draw Sharp", "Pinch", "Scrape",
    "Fill", "Plateau", "Subdivide", "Collapse", "Face Sets", "Nudge", "Thumb",
    "Rotate", "Elastic Deform", "Relax", "Multiplane Scrape", "Clay Thumb",
    "Layer"]
VOXEL_BRUSHES = ["Draw", "Subtract", "Smooth", "Flatten", "Inflate", "Crease",
                 "Clay Add", "Clay Strips", "Pinch", "Scrape", "Fill"]
CHANNELS = ["Base Color", "Roughness", "Metallic", "Normal", "Height",
            "Emissive", "Subsurface"]
# Named actions that look about rather than change the work.
LOOKING = ("view.", "outliner.", "ui.", "help.", "palette.", "record.",
           "console.", "text.", "mode.", "render_view.", "confirm.",
           "import_notes.", "proposal.")
HAND = ("hand", "replay")


def log_path(project):
    p = Path(project)
    if p.suffix == ".jsonl":
        return p
    return p.with_name(p.stem + ".contrib.jsonl")


def read(paths):
    entries = []
    for path in paths:
        try:
            lines = path.read_text(encoding="utf-8").splitlines()
        except OSError as e:
            sys.exit(f"cannot read {path}: {e}")
        for line in lines:
            try:
                e = json.loads(line)
            except json.JSONDecodeError:
                continue  # a line cut short by a crash
            e["project"] = path.name.removesuffix(".contrib.jsonl")
            entries.append(e)
    entries.sort(key=lambda e: e.get("t", ""))
    return entries


def brush_name(e):
    b = e.get("brush", {})
    mode = e.get("mode", "")
    if mode == "sculpt_surface":
        names = SURFACE_BRUSHES
    elif mode == "sculpt_voxel":
        names = VOXEL_BRUSHES
    else:
        c = b.get("channel", -1)
        return "paint " + (CHANNELS[c] if 0 <= c < len(CHANNELS) else "?")
    m = b.get("mode", -1)
    return names[m] if 0 <= m < len(names) else f"brush {m}"


def spread(values):
    values = [v for v in values if isinstance(v, (int, float))]
    if not values:
        return "-"
    if len(values) == 1:
        return f"{values[0]:.3g}"
    return (f"{statistics.median(values):.3g} "
            f"({min(values):.3g}-{max(values):.3g})")


def report(entries, out):
    w = out.write
    sessions = sorted({(e.get("project"), e.get("session")) for e in entries})
    w("# Taste evidence\n\n")
    w(f"{len(entries)} log entries, {len(sessions)} session(s): ")
    w(", ".join(f"{p} {s}" for p, s in sessions) + "\n\n")
    by = Counter((e.get("author"), e.get("type")) for e in entries)
    w("| author | strokes | actions | requests | proposals |\n")
    w("| --- | --- | --- | --- | --- |\n")
    for author in ("hand", "replay", "agent"):
        w(f"| {author} | {by[(author, 'stroke')]} | {by[(author, 'action')]}"
          f" | {by[(author, 'request')]} | {by[(author, 'proposal')]} |\n")

    hand_strokes = [e for e in entries
                    if e.get("author") in HAND and e.get("type") == "stroke"]
    w("\n## The hand's strokes\n\n")
    if not hand_strokes:
        w("None logged.\n")
    else:
        groups = defaultdict(list)
        for e in hand_strokes:
            groups[(e.get("mode"), brush_name(e))].append(e)
        w("| mode | brush | strokes | radius | strength | inverted | "
          "symmetry | duration s | objects |\n")
        w("| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n")
        for (mode, name), group in sorted(groups.items(),
                                          key=lambda kv: -len(kv[1])):
            brushes = [g.get("brush", {}) for g in group]
            inverted = sum(1 for b in brushes if b.get("invert"))
            mirrored = sum(1 for b in brushes
                           if b.get("symmetry_x") or b.get("symmetry_y")
                           or b.get("symmetry_z"))
            objects = Counter(g.get("object", "") for g in group)
            w(f"| {mode} | {name} | {len(group)} | "
              f"{spread([b.get('radius') for b in brushes])} | "
              f"{spread([b.get('strength', b.get('opacity')) for b in brushes])}"
              f" | {inverted} | {mirrored} | "
              f"{spread([g.get('duration') for g in group])} | "
              f"{', '.join(f'{o} {n}' for o, n in objects.most_common(3))} |\n")

    actions = Counter(e.get("action") for e in entries
                      if e.get("author") in HAND and e.get("type") == "action")
    w("\n## The hand's named actions\n\n")
    if not actions:
        w("None logged.\n")
    for name, n in actions.most_common(30):
        kind = "looking" if name.startswith(LOOKING) else "change"
        w(f"- `{name}` x{n} ({kind})\n")

    w("\n## What the agent set and did\n\n")
    sets = defaultdict(list)
    other = Counter()
    for e in entries:
        if e.get("author") != "agent":
            continue
        if e.get("type") == "request" and e.get("method") == "set":
            for k, v in e.get("args", {}).get("values", {}).items():
                sets[k].append(v)
        elif e.get("type") in ("request", "action"):
            other[e.get("method") or e.get("action")] += 1
    for k, values in sorted(sets.items()):
        w(f"- set `{k}`: {', '.join(json.dumps(v) for v in values)}\n")
    for k, n in other.most_common(20):
        w(f"- `{k}` x{n}\n")
    w(f"- strokes: {by[('agent', 'stroke')]}\n")

    w("\n## Proposals\n\n")
    proposals = {}
    for e in entries:
        if e.get("type") == "proposal":
            p = proposals.setdefault(e.get("id"), {"label": e.get("label")})
            if e.get("outcome") == "open":
                p["opened"] = e.get("t")
            else:
                p["outcome"] = e.get("outcome")
                p["decided_by"] = e.get("author")
                p["decided"] = e.get("t")
    corrections = defaultdict(list)
    for e in entries:
        if "correction_of" in e:
            corrections[e["correction_of"]].append(e)
    if not proposals:
        w("None.\n")
    for pid, p in proposals.items():
        w(f"- **{p.get('label')}** ({pid}): {p.get('outcome', 'still open')}"
          f"{' by ' + p['decided_by'] if 'decided_by' in p else ''}\n")
        fixes = corrections.get(pid, [])
        if fixes:
            kinds = Counter(brush_name(f) if f.get("type") == "stroke"
                            else f.get("action") for f in fixes)
            w(f"  - corrected by the hand: {len(fixes)} change(s): "
              f"{', '.join(f'{k} x{n}' for k, n in kinds.most_common())}\n")
    kept = sum(1 for p in proposals.values() if p.get("outcome") == "kept")
    rejected = sum(1 for p in proposals.values()
                   if p.get("outcome") == "rejected")
    if proposals:
        w(f"\n{kept} kept ({sum(1 for p in proposals if corrections.get(p))}"
          f" of them corrected), {rejected} rejected.\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("projects", nargs="+",
                        help="projects (.andcc) or their .contrib.jsonl")
    parser.add_argument("--session", help="only this session id")
    parser.add_argument("--last", type=int,
                        help="only the last N sessions")
    ns = parser.parse_args()
    entries = read([log_path(p) for p in ns.projects])
    if ns.session:
        entries = [e for e in entries if e.get("session") == ns.session]
    if ns.last:
        keep = sorted({e.get("session") for e in entries})[-ns.last:]
        entries = [e for e in entries if e.get("session") in keep]
    report(entries, sys.stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main())
