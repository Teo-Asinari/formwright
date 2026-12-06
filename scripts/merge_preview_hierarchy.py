"""Merge a Blender outliner dump into an ANDCCM03/04 .andmesh as ANDCCM04."""
import json
import struct
import sys
from pathlib import Path


def read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise RuntimeError("Truncated preview file")
    return data


def load_scene(path):
    with path.open("rb") as stream:
        magic = read_exact(stream, 8)
        if magic not in (b"ANDCCM03", b"ANDCCM04"):
            raise RuntimeError(f"Unsupported magic {magic!r}")
        flags, nverts, nidx, ndraw, ntex, nlight = struct.unpack("<6I", read_exact(stream, 24))
        ambient = struct.unpack("<3f", read_exact(stream, 12))
        vertices = read_exact(stream, nverts * 32)
        indices = read_exact(stream, nidx * 4)
        draws = read_exact(stream, ndraw * 32)
        textures = []
        for _ in range(ntex):
            header = read_exact(stream, 12)
            _w, _h, nbytes = struct.unpack("<3I", header)
            textures.append(header + read_exact(stream, nbytes))
        lights = read_exact(stream, nlight * 52)
        objects = []
        if magic in (b"ANDCCM03", b"ANDCCM04"):
            (nobj,) = struct.unpack("<I", read_exact(stream, 4))
            for _ in range(nobj):
                (nlen,) = struct.unpack("<I", read_exact(stream, 4))
                name = read_exact(stream, nlen).decode("utf-8")
                first, count = struct.unpack("<II", read_exact(stream, 8))
                parent, kind = -1, 0
                type_code, flags = 0, 0
                if magic == b"ANDCCM04":
                    parent, kind, type_code, flags = struct.unpack("<iBBB", read_exact(stream, 7))
                    read_exact(stream, 1)
                objects.append({"name": name, "first": first, "count": count, "parent": parent,
                                "kind": kind, "type": type_code, "flags": flags})
        return {
            "flags": flags,
            "ambient": ambient,
            "vertices": vertices,
            "indices": indices,
            "draws": draws,
            "textures": textures,
            "lights": lights,
            "objects": objects,
            "nverts": nverts,
            "nidx": nidx,
            "ndraw": ndraw,
            "ntex": ntex,
            "nlight": nlight,
        }


def merge(andmesh, hierarchy, output):
    scene = load_scene(andmesh)
    mesh = {
        obj["name"]: obj
        for obj in scene["objects"]
        if obj["kind"] == 0 and obj["count"] > 0
    }
    sidecar = andmesh.with_suffix(".json")
    if sidecar.exists():
        exported = json.loads(sidecar.read_text(encoding="utf-8")).get("objects", [])
        if exported:
            mesh = {
                item["name"]: {"first": i, "count": 1}
                for i, item in enumerate(exported)
            }
    dumped = json.loads(hierarchy.read_text(encoding="utf-8"))["outliner"]
    nodes = []
    for item in dumped:
        name = item["name"]
        kind = 1 if item.get("kind") == "collection" else 0
        src = mesh.get(name) if kind == 0 else None
        first = src["first"] if src else 0
        count = src["count"] if src else 0
        nodes.append({
            "name": name,
            "first": first,
            "count": count,
            "parent": int(item.get("parent", -1)),
            "kind": kind,
            "type": int(item.get("type", 0)),
            "flags": int(item.get("flags", 0)),
        })
    n = len(nodes)
    children = [[] for _ in range(n)]
    for i, node in enumerate(nodes):
        parent = node["parent"]
        if 0 <= parent < n:
            children[parent].append(i)
    keep = [False] * n

    def mark(i):
        if nodes[i]["count"] > 0:
            keep[i] = True
        for child in children[i]:
            if mark(child):
                keep[i] = True
        return keep[i]

    for i, node in enumerate(nodes):
        if node["parent"] < 0:
            mark(i)
    remap = {}
    out_nodes = []
    for i, node in enumerate(nodes):
        if not keep[i]:
            continue
        parent = node["parent"]
        new_parent = -1 if parent < 0 else remap.get(parent, -1)
        remap[i] = len(out_nodes)
        node = dict(node)
        node["parent"] = new_parent
        out_nodes.append(node)
    if not out_nodes:
        raise RuntimeError("Hierarchy dump did not match any preview objects")

    with output.open("wb") as stream:
        stream.write(b"ANDCCM04")
        stream.write(struct.pack(
            "<IIIIII3f",
            scene["flags"], scene["nverts"], scene["nidx"], scene["ndraw"], scene["ntex"],
            scene["nlight"], *scene["ambient"],
        ))
        stream.write(scene["vertices"])
        stream.write(scene["indices"])
        stream.write(scene["draws"])
        for blob in scene["textures"]:
            stream.write(blob)
        stream.write(scene["lights"])
        stream.write(struct.pack("<I", len(out_nodes)))
        for node in out_nodes:
            encoded = node["name"].encode("utf-8")
            stream.write(struct.pack("<I", len(encoded)))
            stream.write(encoded)
            stream.write(struct.pack("<IIiBBBx", node["first"], node["count"], node["parent"],
                                     node["kind"], node.get("type", 0), node.get("flags", 0)))
    print(f"Wrote {output} with {len(out_nodes)} outliner nodes ({len(mesh)} meshes)")


if __name__ == "__main__":
    merge(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
