#!/usr/bin/env python3
"""Write deterministic organic and hard-surface high/low OBJ benchmarks.

Usage: make_workflow_fixtures.py OUTPUT_DIR
These are acceptance fixtures, not production retopology output.
"""
import math
import sys
from pathlib import Path


def organic(rings, segments, detail):
    positions, uvs, faces = [], [], []
    for row in range(rings + 1):
        theta = math.pi * row / rings
        for col in range(segments + 1):
            phi = math.tau * col / segments
            bump = detail * math.sin(theta) ** 3 * math.cos(phi * 5)
            radius = 1 + .12 * math.sin(theta * 3) + bump
            positions.append((radius * math.sin(theta) * math.cos(phi),
                              1.35 * math.cos(theta),
                              .8 * radius * math.sin(theta) * math.sin(phi)))
            uvs.append((.02 + .96 * col / segments,
                        .02 + .96 * row / rings))
    for row in range(rings):
        for col in range(segments):
            a = row * (segments + 1) + col
            b = a + segments + 1
            if row:
                faces.append((a, a + 1, b))
            if row + 1 < rings:
                faces.append((a + 1, b + 1, b))
    return positions, uvs, faces


def hard_surface(detail):
    # A rotated rectangular prop: its broad faces have oblique normals, so
    # nonuniform object scale exercises inverse-transpose bake normals.
    vertices, uvs, faces = [], [], []
    corners = [(-1, -.6, -.25), (1, -.6, -.25), (1, .6, -.25),
               (-1, .6, -.25), (-1, -.6, .25), (1, -.6, .25),
               (1, .6, .25), (-1, .6, .25)]
    quads = [(4, 5, 6, 7), (1, 0, 3, 2), (0, 4, 7, 3),
             (5, 1, 2, 6), (3, 7, 6, 2), (0, 1, 5, 4)]
    angle = .4
    for side, quad in enumerate(quads):
        base = len(vertices)
        tile_x, tile_y = side % 4, side // 4
        for k, corner in enumerate(quad):
            x, y, z = corners[corner]
            # Keep the source watertight while adding a small high/low
            # offset, exercising cage/edge projection on all six faces.
            if detail:
                x *= 1.01
                y *= 1.01
                z *= 1.01
            vertices.append((x * math.cos(angle) + z * math.sin(angle), y,
                             -x * math.sin(angle) + z * math.cos(angle)))
            u, v = ((0, 0), (1, 0), (1, 1), (0, 1))[k]
            uvs.append(((tile_x + .08 + .84 * u) / 4,
                        (tile_y + .08 + .84 * v) / 2))
        faces.extend(((base, base + 1, base + 2),
                      (base, base + 2, base + 3)))
    return vertices, uvs, faces


def write_obj(path, pairs):
    lines, offset = [], 1
    for name, (vertices, uvs, faces) in pairs:
        lines.append("o " + name)
        lines.extend("v %.9g %.9g %.9g" % v for v in vertices)
        lines.extend("vt %.9g %.9g" % uv for uv in uvs)
        for face in faces:
            lines.append("f " + " ".join(f"{i + offset}/{i + offset}"
                                         for i in face))
        offset += len(vertices)
    path.write_text("\n".join(lines) + "\n")


def main():
    root = Path(sys.argv[1])
    root.mkdir(parents=True, exist_ok=True)
    write_obj(root / "organic.obj", [("Organic_Low", organic(12, 24, 0)),
                                      ("Organic_High", organic(32, 64, .025))])
    write_obj(root / "hard-surface.obj", [("Hard_Low", hard_surface(False)),
                                           ("Hard_High", hard_surface(True))])
    print(root.resolve())


if __name__ == "__main__":
    main()
