"""Writes a glTF scene exercising the BSDF inputs: glass, coat, sheen,
alpha clip, emission, on a floor, with a camera. Usage: make_bsdf_scene.py OUT.gltf"""
import base64
import json
import math
import struct
import sys

out = sys.argv[1]
buf = bytearray()
accessors, views, meshes, nodes, materials = [], [], [], [], []


def add_view(data, target):
    off = len(buf)
    buf.extend(data)
    while len(buf) % 4:
        buf.append(0)
    views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), "target": target})
    return len(views) - 1


def add_mesh(verts, norms, uvs, idx, mat):
    lo = [min(v[i] for v in verts) for i in range(3)]
    hi = [max(v[i] for v in verts) for i in range(3)]
    pv = add_view(b"".join(struct.pack("<3f", *v) for v in verts), 34962)
    nv = add_view(b"".join(struct.pack("<3f", *n) for n in norms), 34962)
    tv = add_view(b"".join(struct.pack("<2f", *t) for t in uvs), 34962)
    iv = add_view(b"".join(struct.pack("<I", i) for i in idx), 34963)
    a = len(accessors)
    accessors.extend([
        {"bufferView": pv, "componentType": 5126, "count": len(verts), "type": "VEC3", "min": lo, "max": hi},
        {"bufferView": nv, "componentType": 5126, "count": len(verts), "type": "VEC3"},
        {"bufferView": tv, "componentType": 5126, "count": len(verts), "type": "VEC2"},
        {"bufferView": iv, "componentType": 5125, "count": len(idx), "type": "SCALAR"},
    ])
    meshes.append({"primitives": [{"attributes": {"POSITION": a, "NORMAL": a + 1, "TEXCOORD_0": a + 2},
                                   "indices": a + 3, "material": mat}]})
    return len(meshes) - 1


def sphere(cx, cy, cz, r, mat, rings=32, segs=64):
    v, n, t, idx = [], [], [], []
    for i in range(rings + 1):
        th = math.pi * i / rings
        for j in range(segs + 1):
            ph = 2 * math.pi * j / segs
            d = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
            v.append((cx + r * d[0], cy + r * d[1], cz + r * d[2]))
            n.append(d)
            t.append((j / segs, i / rings))
    for i in range(rings):
        for j in range(segs):
            a = i * (segs + 1) + j
            b = a + segs + 1
            idx += [a, b, a + 1, a + 1, b, b + 1]
    return add_mesh(v, n, t, idx, mat)


def quad(corners, normal, mat):
    v = list(corners)
    return add_mesh(v, [normal] * 4, [(0, 0), (1, 0), (1, 1), (0, 1)], [0, 1, 2, 0, 2, 3], mat)


def material(name, base, rough, metal=0.0, **extra):
    m = {"name": name, "pbrMetallicRoughness": {"baseColorFactor": list(base) + [extra.pop("alpha", 1.0)],
                                                "roughnessFactor": rough, "metallicFactor": metal}}
    ext = {}
    for key, value in extra.items():
        if key.startswith("KHR_"):
            ext[key] = value
        else:
            m[key] = value
    if ext:
        m["extensions"] = ext
    materials.append(m)
    return len(materials) - 1


floor_m = material("Floor", (0.6, 0.6, 0.6), 0.6)
glass_m = material("Glass", (1.0, 0.85, 0.7), 0.05, KHR_materials_transmission={"transmissionFactor": 1.0},
                   KHR_materials_ior={"ior": 1.5})
coat_m = material("Coated", (0.6, 0.05, 0.05), 0.6, KHR_materials_clearcoat={"clearcoatFactor": 1.0,
                                                                             "clearcoatRoughnessFactor": 0.05})
sheen_m = material("Velvet", (0.1, 0.05, 0.25), 0.9, KHR_materials_sheen={"sheenColorFactor": [0.9, 0.7, 1.0],
                                                                         "sheenRoughnessFactor": 0.4})
leaf_m = material("Leaf", (0.2, 0.6, 0.15), 0.7, alpha=0.3, alphaMode="MASK", alphaCutoff=0.5)
veil_m = material("Veil", (0.9, 0.9, 0.95), 0.5, alpha=0.5, alphaMode="BLEND")
lamp_m = material("Lamp", (0.0, 0.0, 0.0), 1.0, emissiveFactor=[1.0, 0.6, 0.3],
                  KHR_materials_emissive_strength={"emissiveStrength": 8.0})

S = 6.0
nodes.append({"name": "Floor", "mesh": quad([(-S, 0, S), (S, 0, S), (S, 0, -S), (-S, 0, -S)], (0, 1, 0), floor_m)})
nodes.append({"name": "Glass", "mesh": sphere(-1.6, 1.0, 0.0, 1.0, glass_m)})
nodes.append({"name": "Coated", "mesh": sphere(0.6, 1.0, -0.6, 1.0, coat_m)})
nodes.append({"name": "Velvet", "mesh": sphere(2.4, 0.8, 1.0, 0.8, sheen_m)})
nodes.append({"name": "Leaf", "mesh": quad([(-1, 0.01, 2.2), (1, 0.01, 2.2), (1, 1.8, 2.2), (-1, 1.8, 2.2)], (0, 0, 1), leaf_m)})
nodes.append({"name": "Veil", "mesh": quad([(1.2, 0.01, 2.6), (3.4, 0.01, 2.6), (3.4, 2.4, 2.6), (1.2, 2.4, 2.6)], (0, 0, 1), veil_m)})
nodes.append({"name": "Lamp", "mesh": quad([(-3, 0.5, -3), (-1, 0.5, -3), (-1, 3.0, -3), (-3, 3.0, -3)], (0, 0, 1), lamp_m)})
# Camera at (0, 3, 9) looking at (0, 0.8, 0).
eye, at = (0.0, 3.0, 9.0), (0.0, 0.8, 0.0)
d = [at[i] - eye[i] for i in range(3)]
pitch = math.atan2(d[1], math.hypot(d[0], d[2]))
q = (math.sin(pitch / 2), 0.0, 0.0, math.cos(pitch / 2))
nodes.append({"name": "Camera", "camera": 0, "translation": list(eye), "rotation": list(q)})

doc = {
    "asset": {"version": "2.0", "generator": "formwright bsdf test"},
    "extensionsUsed": ["KHR_materials_transmission", "KHR_materials_ior", "KHR_materials_clearcoat",
                       "KHR_materials_sheen", "KHR_materials_emissive_strength"],
    "scene": 0, "scenes": [{"nodes": list(range(len(nodes)))}],
    "nodes": nodes, "meshes": meshes, "materials": materials,
    "cameras": [{"type": "perspective", "perspective": {"yfov": 0.7, "znear": 0.1, "zfar": 100.0}}],
    "accessors": accessors, "bufferViews": views,
    "buffers": [{"byteLength": len(buf), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode()}],
}
with open(out, "w") as f:
    json.dump(doc, f)
print("wrote", out, len(nodes), "nodes")
