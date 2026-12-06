#!/usr/bin/env python3
"""Bake selected sky assets from an open .blend without saving that file.

Run with Blender --background --factory-startup --disable-autoexec SOURCE
--python scripts/bake_blender_sky.py -- --output DIRECTORY [--width 4096].
The output is a linear HDR panorama, a display preview, and a manifest.
"""
import argparse
import json
import math
from pathlib import Path
import sys

import bpy


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True)
    parser.add_argument("--width", type=int, default=4096)
    parser.add_argument("--samples", type=int, default=32)
    args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    source_scene = bpy.context.scene
    source_camera = source_scene.camera
    camera_position = [0.0, 0.0, 0.0]
    scene = bpy.data.scenes.new("Formwright sky export")
    bpy.context.window.scene = scene
    # Reuse the source nebula's procedural branch as a distant world shader.
    # A literal volume-box render has a rectangular edge and takes minutes;
    # this adaptation evaluates its own noise/ramp network over the sky.
    source_tree = bpy.data.materials["Nebula 1"].node_tree
    world = bpy.data.worlds.new("Formwright adapted Nebula 1")
    world.use_nodes = True
    scene.world = world
    tree = world.node_tree
    tree.nodes.clear()
    copies = {}
    for old in source_tree.nodes:
        if old.type in {"OUTPUT_MATERIAL", "PRINCIPLED_VOLUME"}:
            continue
        new = tree.nodes.new(old.bl_idname)
        new.name = old.name
        copies[old.name] = new
        for attribute in ("blend_type", "data_type", "noise_dimensions", "noise_type",
                          "normalize", "feature", "distance", "voronoi_dimensions"):
            if hasattr(old, attribute) and hasattr(new, attribute):
                setattr(new, attribute, getattr(old, attribute))
        for source_input in old.inputs:
            target_input = next((i for i in new.inputs if i.identifier == source_input.identifier), None)
            if target_input is not None and hasattr(source_input, "default_value"):
                target_input.default_value = source_input.default_value
        if old.type == "VALTORGB":
            new.color_ramp.interpolation = old.color_ramp.interpolation
            for i, element in enumerate(old.color_ramp.elements):
                dest = new.color_ramp.elements[i] if i < 2 else new.color_ramp.elements.new(element.position)
                dest.position, dest.color = element.position, element.color
    for link in source_tree.links:
        if link.from_node.name not in copies or link.to_node.name not in copies:
            continue
        source_socket = next(s for s in copies[link.from_node.name].outputs if s.identifier == link.from_socket.identifier)
        if link.from_node.type == "TEX_COORD":
            source_socket = copies[link.from_node.name].outputs["Normal"]
        target_socket = next(s for s in copies[link.to_node.name].inputs if s.identifier == link.to_socket.identifier)
        tree.links.new(source_socket, target_socket)
    tint = tree.nodes.new("ShaderNodeMixRGB")
    tint.inputs[1].default_value = (0.0005, 0.0007, 0.0013, 1)
    tint.inputs[2].default_value = (0.025, 0.029, 0.045, 1)
    tree.links.new(copies["Brightness/Contrast"].outputs[0], tint.inputs[0])
    background = tree.nodes.new("ShaderNodeBackground")
    tree.links.new(tint.outputs[0], background.inputs[0])
    output_node = tree.nodes.new("ShaderNodeOutputWorld")
    tree.links.new(background.outputs[0], output_node.inputs[0])
    # The source's layered moon motif, lifted above the ocean horizon.
    moon_layout = [("Sphere.002", 0, 23, 13), ("Sphere.001", 0, 20, 8),
                   ("Sphere.005", 0, 17, 4.8), ("Sphere.003", 0, 15, 2.4),
                   ("Sphere.004", -28, 30, 1.2)]
    kept = ["Nebula 1 (adapted world)"]
    for name, azimuth, elevation, diameter in moon_layout:
        source = bpy.data.objects[name]
        obj = source.copy()
        obj.parent = None
        scene.collection.objects.link(obj)
        obj.hide_render = False
        obj.hide_set(False)
        if hasattr(obj, "visible_camera"):
            obj.visible_camera = True
        azimuth, elevation = math.radians(azimuth), math.radians(elevation)
        distance = 100 + len(kept) * -8
        obj.location = (distance * math.sin(azimuth) * math.cos(elevation),
                        distance * math.cos(azimuth) * math.cos(elevation),
                        distance * math.sin(elevation))
        size = 2 * distance * math.tan(math.radians(diameter) / 2)
        obj.dimensions = (size, size, size)
        kept.append(name)
    from mathutils import Vector
    light_data = bpy.data.lights.new("Sky moon key", "SUN")
    light_data.energy = 2.0
    light_data.angle = math.radians(2)
    light = bpy.data.objects.new("Sky moon key", light_data)
    scene.collection.objects.link(light)
    light.rotation_euler = Vector((0.4, 0.6, -0.7)).to_track_quat("-Z", "Y").to_euler()
    camera_data = bpy.data.cameras.new("Formwright sky bake")
    camera = bpy.data.objects.new("Formwright sky bake", camera_data)
    scene.collection.objects.link(camera)
    camera.location = camera_position
    camera.rotation_euler = (math.pi / 2, 0, 0)
    camera_data.type = "PANO"
    camera_data.panorama_type = "EQUIRECTANGULAR"
    scene.camera = camera
    scene.render.engine = "CYCLES"
    scene.cycles.samples = args.samples
    scene.cycles.use_denoising = True
    scene.cycles.volume_step_rate = 1.0
    scene.cycles.volume_max_steps = 512
    prefs = bpy.context.preferences.addons["cycles"].preferences
    device_names = []
    for backend in ("OPTIX", "CUDA"):
        try:
            prefs.compute_device_type = backend
            prefs.get_devices()
            devices = [d for d in prefs.devices if d.type == backend]
            if devices:
                for d in prefs.devices:
                    d.use = d in devices
                scene.cycles.device = "GPU"
                device_names = [d.name for d in devices]
                break
        except (TypeError, RuntimeError):
            continue
    scene.render.resolution_x = args.width
    scene.render.resolution_y = args.width // 2
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.use_nodes = False
    scene.render.image_settings.file_format = "HDR"
    scene.render.filepath = str(output / "sculpture-night.hdr")
    print("SKY_BAKE " + json.dumps({"objects": kept, "camera": camera_position,
          "gpu": device_names, "resolution": args.width}), flush=True)
    bpy.ops.render.render(write_still=True)
    scene.view_settings.view_transform = "AgX"
    scene.view_settings.exposure = 0
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGB"
    scene.render.image_settings.color_depth = "8"
    bpy.data.images["Render Result"].save_render(str(output / "preview.png"), scene=scene)
    manifest = {"source": bpy.data.filepath, "objects": kept,
                "source_camera": source_camera.name,
                "camera_position": camera_position,
                "moon_layout": moon_layout, "width": args.width, "samples": args.samples,
                "gpu": device_names,
                "notes": "Source moon geometry and materials, with Nebula 1 procedural nodes adapted to the world; new moon key light and sky placement. No source file saved."}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
