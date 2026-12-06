"""Writes the .blend fixtures tests/test_blend_io.cpp reads.

Run with each Blender whose file format the importer claims:
    blender --background --factory-startup --python scripts/make_blend_fixtures.py -- OUT_DIR

Writes OUT_DIR/scene_<major><minor>.blend (zstd-compressed) and
scene_<major><minor>_raw.blend (uncompressed). The scene is built from exact
numbers so the test can check them without Blender present.
"""
import math
import sys
from pathlib import Path

import bpy

out_dir = Path(sys.argv[sys.argv.index("--") + 1])
out_dir.mkdir(parents=True, exist_ok=True)

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene


def image(name, pixels, non_color):
    img = bpy.data.images.new(name, 2, 2, alpha=True)
    # Colour space first: changing it afterwards regenerates the pixels and
    # leaves nothing to pack.
    if non_color:
        img.colorspace_settings.name = "Non-Color"
    img.pixels = [c for px in pixels for c in px]
    img.pack()
    assert img.packed_file is not None, name
    return img


def principled(name, base, roughness, metallic):
    mat = bpy.data.materials.new(name)
    mat.use_nodes = True
    bsdf = mat.node_tree.nodes["Principled BSDF"]
    bsdf.inputs["Base Color"].default_value = (*base, 1.0)
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    return mat, bsdf


red, _ = principled("Red", (0.5, 0.1, 0.05), 0.3, 0.0)
glow, glow_bsdf = principled("Glow", (0.2, 0.2, 0.2), 0.6, 1.0)
emission_input = "Emission Color" if "Emission Color" in glow_bsdf.inputs else "Emission"
glow_bsdf.inputs[emission_input].default_value = (1.0, 0.5, 0.25, 1.0)
glow_bsdf.inputs["Emission Strength"].default_value = 1.0
# Cycles keeps Emission Sampling in its add-on's material properties.
glow.cycles.emission_sampling = "FRONT"

# Base colour from one image; roughness from the green channel of another.
painted, painted_bsdf = principled("Painted", (1.0, 1.0, 1.0), 0.5, 0.0)
nodes, links = painted.node_tree.nodes, painted.node_tree.links
albedo = nodes.new("ShaderNodeTexImage")
# Bottom-left red, bottom-right green, top-left blue, top-right white.
albedo.image = image("albedo", [(1, 0, 0, 1), (0, 1, 0, 1), (0, 0, 1, 1), (1, 1, 1, 1)], False)
links.new(albedo.outputs["Color"], painted_bsdf.inputs["Base Color"])
packed = nodes.new("ShaderNodeTexImage")
packed.image = image("orm", [(0, 0.25, 1, 1)] * 4, True)
split = nodes.new("ShaderNodeSeparateColor")
links.new(packed.outputs["Color"], split.inputs["Color"])
links.new(split.outputs["Green"], painted_bsdf.inputs["Roughness"])
links.new(split.outputs["Blue"], painted_bsdf.inputs["Metallic"])

# A node group wrapping a Principled BSDF, with its colour and roughness
# given as group inputs, behind a Mix Shader that favours it (fac 0.2).
group = bpy.data.node_groups.new("Stone", "ShaderNodeTree")


def group_socket(name, in_out, socket_type):
    if hasattr(group, "interface"):  # 4.0 onwards
        group.interface.new_socket(name, in_out=in_out, socket_type=socket_type)
    elif in_out == "INPUT":
        group.inputs.new(socket_type, name)
    else:
        group.outputs.new(socket_type, name)


group_socket("Tint", "INPUT", "NodeSocketColor")
group_socket("Rough", "INPUT", "NodeSocketFloat")
group_socket("BSDF", "OUTPUT", "NodeSocketShader")
g_in = group.nodes.new("NodeGroupInput")
g_out = group.nodes.new("NodeGroupOutput")
g_bsdf = group.nodes.new("ShaderNodeBsdfPrincipled")
# The tint reaches the BSDF halfway mixed with white: (0.6, 0.7, 0.8).
tint_mix = group.nodes.new("ShaderNodeMix")
tint_mix.data_type = "RGBA"
by_id = {sock.identifier: sock for sock in tint_mix.inputs}
by_id["Factor_Float"].default_value = 0.5
by_id["B_Color"].default_value = (1.0, 1.0, 1.0, 1.0)
group.links.new(g_in.outputs[0], by_id["A_Color"])
result = next(o for o in tint_mix.outputs if o.identifier == "Result_Color")
group.links.new(result, g_bsdf.inputs["Base Color"])
group.links.new(g_in.outputs[1], g_bsdf.inputs["Roughness"])
group.links.new(g_bsdf.outputs[0], g_out.inputs[0])
grouped = bpy.data.materials.new("Grouped")
grouped.use_nodes = True
g_nodes = grouped.node_tree.nodes
g_nodes.remove(g_nodes["Principled BSDF"])
use = g_nodes.new("ShaderNodeGroup")
use.node_tree = group
use.inputs[0].default_value = (0.2, 0.4, 0.6, 1.0)
use.inputs[1].default_value = 0.7
other = g_nodes.new("ShaderNodeBsdfDiffuse")
other.inputs["Color"].default_value = (1.0, 0.0, 0.0, 1.0)
mix = g_nodes.new("ShaderNodeMixShader")
mix.inputs["Fac"].default_value = 0.2
grouped.node_tree.links.new(use.outputs[0], mix.inputs[1])
grouped.node_tree.links.new(other.outputs[0], mix.inputs[2])
grouped.node_tree.links.new(mix.outputs[0],
                            g_nodes["Material Output"].inputs["Surface"])

props = bpy.data.collections.new("Props")
scene.collection.children.link(props)

# A unit quad pair: two faces, two materials, a known UV layout.
mesh = bpy.data.meshes.new("Pair")
mesh.from_pydata(
    [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (2, 1, 0)],
    [],
    [(0, 1, 2, 3), (1, 4, 5, 2)],
)
uv = mesh.uv_layers.new(name="UVMap")
for loop in mesh.loops:
    co = mesh.vertices[loop.vertex_index].co
    uv.data[loop.index].uv = (co.x * 0.5, co.y)
mesh.materials.append(red)
mesh.materials.append(painted)
mesh.polygons[1].material_index = 1
pair = bpy.data.objects.new("Pair", mesh)
pair.location = (1.0, 2.0, 3.0)
pair.rotation_euler = (0.0, 0.0, math.pi / 2)
pair.scale = (2.0, 2.0, 2.0)
# Custom properties of every kind an add-on stores (read_id_property).
pair["formwright"] = {"number": 3, "real": 0.5, "text": "hi",
                    "list": [1.5, 2.5], "items": [{"k": 1}, {"k": 2}]}
props.objects.link(pair)

# A U-shaped n-gon (area 5, notch at 1<x<2, 1<y<2): a triangle fan from
# its first corner would cover the notch.
ell = bpy.data.meshes.new("Ell")
ell.from_pydata(
    [(0, 0, 0), (3, 0, 0), (3, 2, 0), (2, 2, 0), (2, 1, 0), (1, 1, 0),
     (1, 2, 0), (0, 2, 0)],
    [],
    [(0, 1, 2, 3, 4, 5, 6, 7)],
)
ell.materials.append(glow)
ell_ob = bpy.data.objects.new("Ell", ell)
ell_ob.parent = pair
ell_ob.location = (0.0, 0.0, 1.0)
props.objects.link(ell_ob)

# Smooth-shaded, with a modifier the importer cannot evaluate.
bpy.ops.mesh.primitive_uv_sphere_add(segments=16, ring_count=8, radius=0.5, location=(0, 0, 5))
sphere = bpy.context.active_object
sphere.name = "Ball"
bpy.ops.object.shade_smooth()
sphere.modifiers.new("Subdivision", "SUBSURF")

# A collection instance of a collection kept out of the view layer, the
# usual way to lay out copies. Offset (0,0,1), instanced at (10,0,0).
parts = bpy.data.collections.new("Parts")
parts.instance_offset = (0.0, 0.0, 1.0)
scene.collection.children.link(parts)
tri = bpy.data.meshes.new("Tri")
tri.from_pydata([(0, 0, 1), (1, 0, 1), (0, 1, 1)], [], [(0, 1, 2)])
parts.objects.link(bpy.data.objects.new("Tri", tri))
bpy.context.view_layer.layer_collection.children["Parts"].exclude = True
copy = bpy.data.objects.new("Copy", None)
copy.instance_type = "COLLECTION"
copy.instance_collection = parts
copy.location = (10.0, 0.0, 0.0)
scene.collection.objects.link(copy)

# The Principled BSDF's other inputs (Blender 4 names), on a triangle inside
# the scene's bounds so framing is unchanged.
lens_mat, lens_bsdf = principled("Lens", (0.9, 0.8, 0.7), 0.1, 0.0)
for name, value in (("Transmission Weight", 1.0), ("IOR", 1.33),
                    ("Coat Weight", 0.5), ("Coat Roughness", 0.2),
                    ("Sheen Weight", 0.3), ("Sheen Roughness", 0.4),
                    ("Specular IOR Level", 0.7), ("Alpha", 0.6)):
    lens_bsdf.inputs[name].default_value = value
lens_bsdf.inputs["Sheen Tint"].default_value = (0.2, 0.4, 0.6, 1.0)
lens_bsdf.inputs["Specular Tint"].default_value = (1.0, 0.5, 0.25, 1.0)
lens = bpy.data.meshes.new("Lens")
lens.from_pydata([(0, 0, 0), (0.5, 0, 0), (0, 0.5, 0)], [], [(0, 1, 2)])
lens.materials.append(lens_mat)
scene.collection.objects.link(bpy.data.objects.new("Lens", lens))

hidden = bpy.data.objects.new("Hidden", bpy.data.meshes.new("HiddenMesh"))
hidden.data.from_pydata([(0, 0, 0), (1, 0, 0), (0, 1, 0)], [], [(0, 1, 2)])
hidden.hide_render = True
hidden.data.materials.append(grouped)
scene.collection.objects.link(hidden)

for kind, energy, loc in (("POINT", 100.0, (0, 0, 4)), ("SUN", 3.0, (0, 0, 10)), ("SPOT", 500.0, (4, 0, 4))):
    light = bpy.data.lights.new(kind.title(), kind)
    light.energy = energy
    light.color = (1.0, 0.9, 0.8)
    if kind == "SPOT":
        light.spot_size = math.radians(60.0)
        light.spot_blend = 0.5
    if kind == "POINT":
        light.shadow_soft_size = 0.25
    if kind == "SUN":
        light.angle = math.radians(2.0)
    ob = bpy.data.objects.new(kind.title(), light)
    ob.location = loc
    scene.collection.objects.link(ob)

# An area light: a rectangle turned a quarter about Z and stretched along its
# own X, so its size and axis both come from the object.
area = bpy.data.lights.new("Area", "AREA")
area.energy = 50.0
area.shape = "RECTANGLE"
area.size = 2.0
area.size_y = 0.5
area_ob = bpy.data.objects.new("Area", area)
area_ob.location = (0.0, 3.0, 3.0)
area_ob.rotation_euler = (0.0, 0.0, math.pi / 2)
area_ob.scale = (1.5, 1.0, 1.0)
scene.collection.objects.link(area_ob)

cam = bpy.data.cameras.new("Cam")
cam.lens = 50.0
cam.sensor_width = 36.0
cam.sensor_fit = "AUTO"
cam.clip_start = 0.5
cam.clip_end = 200.0
cam.dof.use_dof = True
cam.dof.aperture_fstop = 4.0
cam.dof.focus_distance = 7.0
cam.dof.aperture_blades = 6
cam.dof.aperture_rotation = math.radians(15.0)
cam.dof.aperture_ratio = 1.5
cam_ob = bpy.data.objects.new("Cam", cam)
cam_ob.location = (0.0, -10.0, 0.0)
cam_ob.rotation_euler = (math.pi / 2, 0.0, 0.0)
scene.collection.objects.link(cam_ob)
scene.camera = cam_ob
# Focused on the ball, 10 along the view, whatever the typed distance says.
cam.dof.focus_object = sphere

# A fog cube: a Principled Volume and no surface, inside the scene's bounds.
fog_mat = bpy.data.materials.new("Fog")
fog_mat.use_nodes = True
fog_nodes = fog_mat.node_tree.nodes
fog_nodes.remove(fog_nodes["Principled BSDF"])
fog_volume = fog_nodes.new("ShaderNodeVolumePrincipled")
fog_volume.inputs["Density"].default_value = 2.0
fog_volume.inputs["Color"].default_value = (0.8, 0.6, 0.4, 1.0)
fog_volume.inputs["Anisotropy"].default_value = 0.3
fog_mat.node_tree.links.new(fog_volume.outputs["Volume"],
                            fog_nodes["Material Output"].inputs["Volume"])
fog = bpy.data.meshes.new("Fog")
fog.from_pydata(
    [(x, y, z) for x in (-0.25, 0.25) for y in (-0.25, 0.25) for z in (1.75, 2.25)],
    [],
    [(0, 1, 3, 2), (4, 6, 7, 5), (0, 2, 6, 4), (1, 5, 7, 3), (0, 4, 5, 1), (2, 3, 7, 6)],
)
fog.materials.append(fog_mat)
scene.collection.objects.link(bpy.data.objects.new("Fog", fog))
scene.render.resolution_x, scene.render.resolution_y = 1920, 1080

world = bpy.data.worlds.new("World")
world.use_nodes = True
background = world.node_tree.nodes["Background"]
background.inputs["Color"].default_value = (0.1, 0.2, 0.3, 1.0)
background.inputs["Strength"].default_value = 0.5
scene.world = world

tag = f"{bpy.app.version[0]}{bpy.app.version[1]}"
bpy.ops.wm.save_as_mainfile(filepath=str(out_dir / f"scene_{tag}.blend"), compress=True)
bpy.ops.wm.save_as_mainfile(filepath=str(out_dir / f"scene_{tag}_raw.blend"), compress=False)
print("fixtures written", tag)
