"""Run with Blender --background --disable-autoexec FILE --python SCRIPT -- OUTPUT.

Writes an ANDCCM04 display snapshot of visible mesh objects (geometry, looks,
lights, named object ranges, and collection/parent hierarchy for the outliner).
Impasto stacks are
flattened with the add-on's compositor (all layers, blend modes, and masks).
Never saves the blend file. Do not use --factory-startup: Impasto RNA must load.
"""
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile

import bpy
from mathutils import Vector
import numpy as np

MAX_VERTS = 20_000_000
MAX_INDICES = 120_000_000
MAX_TEXTURE = 1024


def y_up(v):
    return np.array([v[0], v[2], -v[1]], dtype=np.float64)


def socket_default(socket):
    if socket is None or not hasattr(socket, "default_value"):
        return None
    val = socket.default_value
    try:
        return [float(x) for x in val[:3]]
    except TypeError:
        return float(val)


def principled(mat):
    if not mat or not mat.node_tree:
        return None
    for node in mat.node_tree.nodes:
        if node.type == "BSDF_PRINCIPLED":
            return node
    return None


def encode_srgb8(linear_rgba):
    rgb = np.clip(linear_rgba[..., :3], 0.0, None)
    srgb = np.power(rgb, 1.0 / 2.2)
    alpha = np.clip(linear_rgba[..., 3:4], 0.0, 1.0)
    out = np.concatenate([srgb, alpha], axis=-1)
    return np.clip(np.rint(out * 255.0), 0, 255).astype(np.uint8)


def ensure_impasto():
    import addon_utils
    _, enabled = addon_utils.check("impasto")
    if enabled:
        return True
    addon_utils.enable("impasto", default_set=False, persistent=False)
    _, enabled = addon_utils.check("impasto")
    return bool(enabled)


def flatten_impasto(mat):
    """Composite the full Impasto stack. Does not write into the blend."""
    from impasto import engine, flatten_export, snapshot
    tree = engine.find_stack_for_material(mat)
    if tree is None:
        return None
    stack = snapshot.snapshot(tree, mat)
    look = {"base": [0.8, 0.8, 0.8], "roughness": 0.5, "metallic": 0.0,
            "rgba": None, "width": 0, "height": 0, "source": "impasto"}
    if "base_color" in stack.channels:
        data = flatten_export.composite_channel(stack, "base_color", MAX_TEXTURE, MAX_TEXTURE)
        look["rgba"] = np.ascontiguousarray(encode_srgb8(data)).tobytes()
        look["width"] = look["height"] = MAX_TEXTURE
        mean = np.clip(np.power(np.clip(data[..., :3].mean(axis=(0, 1)), 0, None), 1.0 / 2.2), 0, 1)
        look["base"] = [float(c) for c in mean]
    if "roughness" in stack.channels:
        data = flatten_export.composite_channel(stack, "roughness", 32, 32)
        look["roughness"] = float(np.clip(data[..., 0].mean(), 0, 1))
    if "metallic" in stack.channels:
        data = flatten_export.composite_channel(stack, "metallic", 32, 32)
        look["metallic"] = float(np.clip(data[..., 0].mean(), 0, 1))
    return look


def principled_constants(mat):
    look = {"base": [0.18, 0.16, 0.14], "roughness": 0.5, "metallic": 0.0,
            "rgba": None, "width": 0, "height": 0, "source": "principled"}
    node = principled(mat)
    if node is None:
        return look
    color = socket_default(node.inputs.get("Base Color"))
    if isinstance(color, list):
        look["base"] = [max(0.0, min(1.0, c)) for c in color[:3]]
    if "Roughness" in node.inputs:
        look["roughness"] = float(node.inputs["Roughness"].default_value)
    if "Metallic" in node.inputs:
        look["metallic"] = float(node.inputs["Metallic"].default_value)
    tex = node.inputs.get("Base Color")
    if tex and tex.is_linked:
        src = tex.links[0].from_node
        if src.type == "TEX_IMAGE" and src.image and src.image.size[0] > 0:
            look["source"] = "image"
            look["image"] = src.image
    return look


def image_rgba8(img, max_size=MAX_TEXTURE):
    width, height = int(img.size[0]), int(img.size[1])
    if width < 1 or height < 1:
        raise RuntimeError(f"Empty image {img.name}")
    pixels = np.empty(width * height * 4, dtype=np.float32)
    img.pixels.foreach_get(pixels)
    pixels = pixels.reshape(height, width, 4)
    if max(width, height) > max_size:
        scale = max(width, height) / max_size
        new_w, new_h = max(1, int(round(width / scale))), max(1, int(round(height / scale)))
        ys = (np.arange(new_h) * height / new_h).astype(np.int32)
        xs = (np.arange(new_w) * width / new_w).astype(np.int32)
        pixels = pixels[ys][:, xs]
        width, height = new_w, new_h
    rgba = encode_srgb8(pixels)
    if not np.isfinite(pixels).all():
        raise RuntimeError(f"Nonfinite pixels in {img.name}")
    return width, height, np.ascontiguousarray(rgba).tobytes()


def material_look(mat, cache):
    key = mat.name if mat else ""
    if key in cache:
        return cache[key]
    look = None
    if mat is not None:
        try:
            look = flatten_impasto(mat)
        except Exception as error:
            print(f"Impasto flatten failed for {mat.name}: {error}", flush=True)
            look = None
    if look is None:
        look = principled_constants(mat)
        if look.get("image") is not None:
            width, height, rgba = image_rgba8(look.pop("image"))
            look["rgba"], look["width"], look["height"] = rgba, width, height
        else:
            look.pop("image", None)
    cache[key] = look
    return look


def collect_lights():
    lights = []
    for obj in bpy.data.objects:
        if obj.type != "LIGHT" or not obj.visible_get():
            continue
        light = obj.data
        loc = y_up(obj.matrix_world.translation)
        direction = y_up(obj.matrix_world.to_3x3() @ Vector((0.0, 0.0, -1.0)))
        norm = np.linalg.norm(direction)
        if norm > 1e-8:
            direction = direction / norm
        else:
            direction = np.array([0.0, -1.0, 0.0])
        kind = {"SUN": 0, "POINT": 1, "SPOT": 2}.get(light.type)
        if kind is None:
            continue
        outer = float(getattr(light, "spot_size", 0.0) or 0.0)
        blend = float(getattr(light, "spot_blend", 0.0) or 0.0)
        inner = outer * (1.0 - blend)
        lights.append(struct.pack(
            "<Bxxx3ff3f3fff",
            kind,
            float(light.color[0]), float(light.color[1]), float(light.color[2]),
            float(light.energy),
            float(loc[0]), float(loc[1]), float(loc[2]),
            float(direction[0]), float(direction[1]), float(direction[2]),
            float(np.cos(inner)) if kind == 2 else 1.0,
            float(np.cos(outer)) if kind == 2 else 0.0,
        ))
        print(f"Light {obj.name}: {light.type} energy={light.energy:g}", flush=True)
    return lights


def world_ambient():
    world = bpy.context.scene.world
    color = np.array([0.03, 0.03, 0.035], dtype=np.float32)
    if world is None:
        return color
    if world.node_tree:
        for node in world.node_tree.nodes:
            if node.type == "BACKGROUND":
                strength = float(node.inputs["Strength"].default_value)
                sock = node.inputs["Color"]
                if not sock.is_linked:
                    color = np.array([float(c) * strength for c in sock.default_value[:3]], dtype=np.float32)
                break
    elif hasattr(world, "color"):
        color = np.array([float(c) for c in world.color[:3]], dtype=np.float32)
    return color


def has_exported_descendant(obj, mesh_draws):
    if obj.name in mesh_draws:
        return True
    return any(has_exported_descendant(child, mesh_draws) for child in obj.children)


def build_outliner_nodes(mesh_draws):
    """View-layer collections, then object parent/child under those collections."""
    nodes = []
    object_index = {}

    def add_object(obj, parent_idx):
        if obj.name in object_index:
            return
        if obj.name not in mesh_draws and not has_exported_descendant(obj, mesh_draws):
            return
        first, count = mesh_draws.get(obj.name, (0, 0))
        object_index[obj.name] = len(nodes)
        type_code = {"MESH": 0, "EMPTY": 1, "LIGHT": 2, "CAMERA": 3}.get(obj.type, 1)
        flags = (1 if getattr(obj, "hide_viewport", False) or obj.hide_get() else 0) | (
            2 if getattr(obj, "hide_render", False) else 0
        )
        nodes.append((obj.name, first, count, parent_idx, 0, type_code, flags))
        for child in obj.children:
            add_object(child, object_index[obj.name])

    def walk_layer(layer, parent_idx):
        if layer.exclude:
            return
        idx = len(nodes)
        coll = layer.collection
        flags = (1 if getattr(coll, "hide_viewport", False) else 0) | (
            2 if getattr(coll, "hide_render", False) else 0
        )
        nodes.append((coll.name, 0, 0, parent_idx, 1, 0, flags))
        for child in layer.children:
            walk_layer(child, idx)
        for obj in layer.collection.objects:
            if obj.parent and obj.parent.name in {item.name for item in layer.collection.objects}:
                continue
            add_object(obj, idx)

    walk_layer(bpy.context.view_layer.layer_collection, -1)
    if not nodes:
        for name, (first, count) in mesh_draws.items():
            nodes.append((name, first, count, -1, 0, 0, 0))
    n = len(nodes)
    children = [[] for _ in range(n)]
    for i, rec in enumerate(nodes):
        parent = rec[3]
        if parent >= 0:
            children[parent].append(i)
    keep = [False] * n

    def mark(i):
        if nodes[i][2] > 0:
            keep[i] = True
        for child in children[i]:
            if mark(child):
                keep[i] = True
        return keep[i]

    for i, rec in enumerate(nodes):
        if rec[3] < 0:
            mark(i)
    remap = {}
    pruned = []
    for i, rec in enumerate(nodes):
        if not keep[i]:
            continue
        name, first, count, parent, kind, type_code, flags = rec
        new_parent = -1 if parent < 0 else remap.get(parent, -1)
        remap[i] = len(pruned)
        pruned.append((name, first, count, new_parent, kind, type_code, flags))
    return pruned


def export(output):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    if not ensure_impasto():
        print("Warning: Impasto add-on did not enable; stacks will not flatten", flush=True)
    depsgraph = bpy.context.evaluated_depsgraph_get()
    objects = []
    mesh_draws = {}
    textures = []
    texture_index = {}
    looks_cache = {}
    draws = []
    vertex_count = index_count = 0
    ambient = world_ambient()

    with tempfile.TemporaryFile(dir=output.parent) as vertices, tempfile.TemporaryFile(dir=output.parent) as indices:
        for obj in bpy.context.scene.objects:
            if obj.type != "MESH" or not obj.visible_get():
                continue
            evaluated = obj.evaluated_get(depsgraph)
            mesh = evaluated.to_mesh()
            try:
                mesh.calc_loop_triangles()
                nv, nt, nloops = len(mesh.vertices), len(mesh.loop_triangles), len(mesh.loops)
                if not nv or not nt:
                    continue
                looks = [material_look(slot.material, looks_cache) for slot in obj.material_slots] \
                    or [material_look(None, looks_cache)]
                # UVs are exported whenever the mesh has them, not only when a
                # material already carries an image: painting needs a UV
                # parameterization on every surface the brush can reach.
                need_uv = bool(mesh.uv_layers)
                if vertex_count + (nt * 3 if need_uv else nv) > MAX_VERTS or index_count + nt * 3 > MAX_INDICES:
                    raise RuntimeError("Preview exceeds 20M vertices / 40M triangles; export a smaller visible selection")

                positions = np.empty(nv * 3, dtype=np.float32)
                normals = np.empty(nv * 3, dtype=np.float32)
                mesh.vertices.foreach_get("co", positions)
                mesh.vertices.foreach_get("normal", normals)
                matrix = np.asarray(evaluated.matrix_world, dtype=np.float64)
                world = positions.reshape(-1, 3) @ matrix[:3, :3].T + matrix[:3, 3]
                normal_matrix = np.linalg.pinv(matrix[:3, :3]).T
                normal = normals.reshape(-1, 3) @ normal_matrix.T
                lengths = np.linalg.norm(normal, axis=1)
                normal /= np.maximum(lengths[:, None], 1e-20)
                world = world[:, [0, 2, 1]] * [1, 1, -1]
                normal = normal[:, [0, 2, 1]] * [1, 1, -1]

                tri_verts = np.empty(nt * 3, dtype=np.uint32)
                mesh.loop_triangles.foreach_get("vertices", tri_verts)
                mat_of = np.zeros(nt, dtype=np.int32)
                if obj.material_slots:
                    mesh.loop_triangles.foreach_get("material_index", mat_of)

                uv = None
                loop_ids = None
                if need_uv:
                    uv = np.empty(nloops * 2, dtype=np.float32)
                    mesh.uv_layers.active.data.foreach_get("uv", uv)
                    uv = uv.reshape(-1, 2)
                    loop_ids = np.empty(nt * 3, dtype=np.int32)
                    mesh.loop_triangles.foreach_get("loops", loop_ids)

                used = np.unique(mat_of)
                exported_tris = 0
                object_first_draw = len(draws)
                for slot in used:
                    look = looks[min(int(slot), len(looks) - 1)]
                    select = np.nonzero(mat_of == slot)[0]
                    if select.size == 0:
                        continue
                    corners = np.stack([select * 3, select * 3 + 1, select * 3 + 2], axis=1).reshape(-1)
                    src = tri_verts[corners]
                    if uv is not None:
                        corner_uv = uv[loop_ids[corners]]
                        # Weld corners that agree on both vertex and UV, splitting
                        # only at real UV seams. Painting gets a parameterization
                        # everywhere without paying the per-corner blowup that
                        # unconditional splitting would cost on a dense mesh.
                        key = np.empty((corners.size, 3), dtype=np.float64)
                        key[:, 0] = src
                        key[:, 1:] = corner_uv
                        _, first, inverse = np.unique(
                            key, axis=0, return_index=True, return_inverse=True)
                        inverse = np.asarray(inverse).reshape(-1)
                        data = np.empty((first.size, 8), dtype="<f4")
                        data[:, :3] = world[src[first]]
                        data[:, 3:6] = normal[src[first]]
                        data[:, 6:8] = corner_uv[first]
                        local_index = inverse.astype("<u4") + vertex_count
                    else:
                        unique, inverse = np.unique(src, return_inverse=True)
                        data = np.empty((unique.size, 8), dtype="<f4")
                        data[:, :3] = world[unique]
                        data[:, 3:6] = normal[unique]
                        data[:, 6:8] = 0
                        local_index = inverse.astype("<u4") + vertex_count
                    if not np.isfinite(data).all():
                        raise RuntimeError(f"Nonfinite geometry in {obj.name}")
                    vertices.write(data.tobytes())
                    indices.write(local_index.tobytes())
                    tex_id = -1
                    if look.get("rgba") is not None:
                        key = f"{look.get('source', 'tex')}:{look['width']}x{look['height']}:{hash(look['rgba'])}"
                        if key not in texture_index:
                            texture_index[key] = len(textures)
                            textures.append((look["width"], look["height"], look["rgba"], key))
                            print(f"Texture {key[:80]}: {look['width']}x{look['height']}", flush=True)
                        tex_id = texture_index[key]
                    draws.append(struct.pack(
                        "<IIfffffi",
                        index_count, local_index.size,
                        look["base"][0], look["base"][1], look["base"][2],
                        look["roughness"], look["metallic"], tex_id,
                    ))
                    vertex_count += data.shape[0]
                    index_count += local_index.size
                    exported_tris += select.size
                n_draws = len(draws) - object_first_draw
                if n_draws:
                    mesh_draws[obj.name] = (object_first_draw, n_draws)
                objects.append({
                    "name": obj.name, "vertices": nv, "triangles": exported_tris,
                    "textured": any(look.get("rgba") for look in looks),
                    "uv": bool(need_uv),
                    "materials": [look.get("source") for look in looks],
                })
                print(f"Exported {obj.name}: {nv:,} vertices, {exported_tris:,} triangles", flush=True)
            finally:
                evaluated.to_mesh_clear()

        if not index_count:
            raise RuntimeError("No visible mesh triangles in the active scene/view layer")
        lights = collect_lights()
        if not lights:
            lights.append(struct.pack(
                "<Bxxx3ff3f3fff",
                0, 1.0, 1.0, 1.0, 2.2,
                0.0, 0.0, 0.0, 0.5, 0.8, 0.7, 1.0, 0.0,
            ))
        object_records = build_outliner_nodes(mesh_draws)
        temporary = output.with_suffix(output.suffix + ".tmp")
        try:
            with temporary.open("wb") as stream:
                stream.write(struct.pack(
                    "<8sIIIIII3f",
                    b"ANDCCM04", 0, vertex_count, index_count, len(draws), len(textures),
                    len(lights), float(ambient[0]), float(ambient[1]), float(ambient[2]),
                ))
                vertices.seek(0)
                indices.seek(0)
                shutil.copyfileobj(vertices, stream)
                shutil.copyfileobj(indices, stream)
                for draw in draws:
                    stream.write(draw)
                for width, height, rgba, _name in textures:
                    stream.write(struct.pack("<III", width, height, len(rgba)))
                    stream.write(rgba)
                for light in lights:
                    stream.write(light)
                stream.write(struct.pack("<I", len(object_records)))
                for name, first, count, parent, kind, type_code, flags in object_records:
                    encoded = name.encode("utf-8")
                    stream.write(struct.pack("<I", len(encoded)))
                    stream.write(encoded)
                    stream.write(struct.pack("<IIiBBBx", first, count, parent, kind, type_code, flags))
            temporary.replace(output)
        finally:
            temporary.unlink(missing_ok=True)

    output.with_suffix(".json").write_text(json.dumps({
        "source": bpy.data.filepath,
        "objects": objects,
        "outliner": [
            {"name": name, "first_draw": first, "draw_count": count, "parent": parent,
             "kind": "collection" if kind else "object", "type": type_code, "flags": flags}
            for name, first, count, parent, kind, type_code, flags in object_records
        ],
        "vertices": vertex_count,
        "triangles": index_count // 3,
        "draws": len(draws),
        "textures": [name for _w, _h, _p, name in textures],
        "lights": len(lights),
    }, indent=2), encoding="utf-8")
    print(
        f"Preview ready: {output} ({vertex_count:,} vertices, {index_count // 3:,} triangles, "
        f"{len(textures)} textures, {len(lights)} lights)",
        flush=True,
    )


def dump_hierarchy(output):
    output = Path(output)
    mesh_draws = {
        obj.name: (0, 1)
        for obj in bpy.context.scene.objects
        if obj.type == "MESH" and obj.visible_get()
    }
    nodes = build_outliner_nodes(mesh_draws)
    output.write_text(json.dumps({
        "source": bpy.data.filepath,
        "outliner": [
            {"name": name, "parent": parent, "kind": "collection" if kind else "object",
             "type": type_code, "flags": flags}
            for name, _first, _count, parent, kind, type_code, flags in nodes
        ],
    }, indent=2), encoding="utf-8")
    print(f"Hierarchy dumped: {output} ({len(nodes)} nodes)", flush=True)


if __name__ == "__main__":
    args = sys.argv[sys.argv.index("--") + 1 :]
    if args and args[0] == "--hierarchy":
        dump_hierarchy(args[1])
    else:
        export(args[0])
