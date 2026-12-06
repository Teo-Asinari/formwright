#!/usr/bin/env python3
"""Writes the example smart materials in resources/smart_materials.

A smart material is a stack of fill layers under mask stacks: materials from
resources/materials, masked by the built-in generators, which read the
object's baked curvature, occlusion and normals when applied. Run with the
build directory on PYTHONPATH:

    PYTHONPATH=build python3 scripts/make_smart_materials.py
"""
import json
import sys
from pathlib import Path

import _andcc_material as mat

ROOT = Path(__file__).resolve().parent.parent
MATERIALS = ROOT / "resources" / "materials"
OUT = ROOT / "resources" / "smart_materials"


def graph(name):
    return json.loads((MATERIALS / (name + ".json")).read_text())


def flat(name, **channels):
    """A single-colour material: channel name -> gray or [r, g, b]."""
    g = mat.Graph(name, size=64)
    for channel, value in channels.items():
        color = value if isinstance(value, list) else [value]
        g.output(channel, g.node("uniform", color=color))
    return json.loads(g.to_json())


def generator(name, **effect):
    graph_json = json.loads(mat.mask_generators()[name].to_json())
    out = {"kind": "generator", "label": name, "generator": graph_json}
    out.update(effect)
    return out


def layer(name, fill, mask=None, blend="normal", opacity=1.0, scale=1):
    out = {"name": name, "blend": blend, "opacity": opacity, "fill": fill,
           "fill_scale": scale}
    if mask is not None:
        out["mask"] = mask
    return out


def worn_red_paint():
    steel = flat("Bare steel", base_color=[0.62, 0.62, 0.6], roughness=0.3,
                 metallic=1.0)
    paint = flat("Red paint", base_color=[0.55, 0.07, 0.05], roughness=0.45,
                 metallic=0.0)
    grime = flat("Grime", base_color=[0.1, 0.08, 0.06], roughness=0.85,
                 metallic=0.0)
    return {
        "format": "formwright.smart_material/1",
        "name": "Worn red paint",
        "layers": [
            layer("Steel", steel),
            # Paint everywhere except where edges wear through.
            layer("Paint", paint, {"start": 1, "effects": [
                generator("edge wear", op="subtract"),
                {"kind": "paint", "label": "touch-ups"},
            ]}),
            layer("Grime", grime, {"start": 0, "effects": [
                generator("cavity dirt"),
                generator("grunge", op="multiply", opacity=0.6),
                {"kind": "paint", "label": "touch-ups"},
            ]}, opacity=0.85),
        ],
    }


def rusty_iron():
    iron = flat("Dark iron", base_color=[0.36, 0.36, 0.37], roughness=0.5,
                metallic=1.0)
    dust = flat("Dust", base_color=[0.55, 0.5, 0.42], roughness=0.95,
                metallic=0.0)
    return {
        "format": "formwright.smart_material/1",
        "name": "Rusty iron",
        "layers": [
            layer("Iron", iron),
            layer("Rust", graph("rusted_steel"), {"start": 0, "effects": [
                generator("grunge"),
                generator("cavity dirt", op="max"),
                {"kind": "paint", "label": "touch-ups"},
            ]}),
            layer("Dust", dust, {"start": 0, "effects": [
                generator("top-down dust"),
                {"kind": "paint", "label": "touch-ups"},
            ]}, opacity=0.7),
        ],
    }


def painted_bricks():
    whitewash = flat("Whitewash", base_color=[0.86, 0.85, 0.8],
                     roughness=0.9, metallic=0.0)
    return {
        "format": "formwright.smart_material/1",
        "name": "Whitewashed bricks",
        "layers": [
            layer("Bricks", graph("brick_wall"), scale=2),
            layer("Whitewash", whitewash, {"start": 1, "effects": [
                generator("grunge", op="subtract", opacity=0.8),
                generator("edge wear", op="subtract"),
                {"kind": "paint", "label": "touch-ups"},
            ]}, opacity=0.9),
        ],
    }


def _smart(name, *layers):
    return {"format": "formwright.smart_material/1", "name": name,
            "layers": list(layers)}


def _touch():
    return {"kind": "paint", "label": "touch-ups"}


def edge_worn_gunmetal():
    gunmetal = flat("Gunmetal", base_color=[0.22, 0.23, 0.25],
                    roughness=0.42, metallic=1.0)
    bright = flat("Bright steel", base_color=[0.78, 0.78, 0.77],
                  roughness=0.22, metallic=1.0)
    oil = flat("Oily grime", base_color=[0.06, 0.05, 0.04], roughness=0.3,
               metallic=0.0)
    return _smart(
        "Edge-worn gunmetal",
        layer("Gunmetal", gunmetal),
        layer("Worn edges", bright, {"start": 0, "effects": [
            generator("edge wear"), _touch()]}),
        layer("Oil", oil, {"start": 0, "effects": [
            generator("cavity dirt"), _touch()]}, opacity=0.7))


def chipped_blue_paint():
    paint = flat("Blue paint", base_color=[0.1, 0.24, 0.5], roughness=0.5,
                 metallic=0.0)
    return _smart(
        "Chipped blue paint",
        layer("Rusted metal", graph("rusted_steel")),
        layer("Paint", paint, {"start": 1, "effects": [
            generator("edge wear", op="subtract"),
            generator("grunge", op="subtract", opacity=0.35), _touch()]}))


def oxidized_copper():
    return _smart(
        "Oxidized copper",
        layer("Copper", graph("copper_patina")),
        layer("Dust", flat("Dust", base_color=[0.6, 0.57, 0.5],
                           roughness=0.95, metallic=0.0),
              {"start": 0, "effects": [generator("top-down dust"),
                                       _touch()]}, opacity=0.5))


def dusty_plastic():
    plastic = flat("Gray plastic", base_color=[0.32, 0.33, 0.35],
                   roughness=0.35, metallic=0.0)
    dust = flat("Dust", base_color=[0.62, 0.6, 0.55], roughness=0.95,
                metallic=0.0)
    scuff = flat("Scuffs", base_color=[0.45, 0.46, 0.47], roughness=0.65,
                 metallic=0.0)
    return _smart(
        "Dusty plastic",
        layer("Plastic", plastic),
        layer("Scuffed edges", scuff, {"start": 0, "effects": [
            generator("edge wear", opacity=0.7), _touch()]}),
        layer("Dust", dust, {"start": 0, "effects": [
            generator("top-down dust"),
            generator("cavity dirt", op="max", opacity=0.6),
            generator("grunge", op="max", opacity=0.35), _touch()]},
              opacity=0.8))


def dirty_rubber():
    mud = flat("Dried mud", base_color=[0.3, 0.24, 0.17], roughness=0.95,
               metallic=0.0)
    return _smart(
        "Dirty rubber",
        layer("Rubber", graph("rubber")),
        layer("Mud", mud, {"start": 0, "effects": [
            generator("cavity dirt"),
            generator("grunge", op="max", opacity=0.6), _touch()]}))


def worn_painted_wood():
    paint = flat("Green paint", base_color=[0.2, 0.36, 0.26],
                 roughness=0.6, metallic=0.0)
    return _smart(
        "Worn painted wood",
        layer("Wood", graph("wood_planks")),
        layer("Paint", paint, {"start": 1, "effects": [
            generator("edge wear", op="subtract"),
            generator("grunge", op="subtract", opacity=0.5), _touch()]}))


def mossy_stone():
    moss = flat("Moss", base_color=[0.18, 0.3, 0.08], roughness=0.95,
                metallic=0.0)
    return _smart(
        "Mossy stone",
        layer("Stone", graph("cobblestone")),
        layer("Moss", moss, {"start": 0, "effects": [
            generator("grunge", opacity=0.8),
            generator("cavity dirt", op="max"),
            generator("top-down dust", op="max"), _touch()]}))


def weathered_concrete():
    stain = flat("Water stains", base_color=[0.22, 0.2, 0.17],
                 roughness=0.8, metallic=0.0)
    return _smart(
        "Weathered concrete",
        layer("Concrete", graph("concrete")),
        layer("Stains", stain, {"start": 0, "effects": [
            generator("cavity dirt"),
            generator("grunge", op="max", opacity=0.5), _touch()]},
              blend="multiply", opacity=0.7))


def worn_gold_leaf():
    gold = graph("polished_gold")
    base = flat("Dark lacquer", base_color=[0.08, 0.04, 0.03],
                roughness=0.4, metallic=0.0)
    return _smart(
        "Worn gold leaf",
        layer("Lacquer", base),
        layer("Gold leaf", gold, {"start": 1, "effects": [
            generator("edge wear", op="subtract"),
            generator("cavity dirt", op="subtract", opacity=0.6),
            _touch()]}))


def muddy_leather():
    mud = flat("Mud", base_color=[0.24, 0.18, 0.12], roughness=0.9,
               metallic=0.0)
    return _smart(
        "Muddy leather",
        layer("Leather", graph("leather")),
        layer("Mud", mud, {"start": 0, "effects": [
            generator("grunge"),
            generator("cavity dirt", op="max"), _touch()]}, opacity=0.8))


def scorched_metal():
    soot = flat("Soot", base_color=[0.03, 0.03, 0.03], roughness=0.9,
                metallic=0.0)
    heat = flat("Heat tint", base_color=[0.35, 0.22, 0.42], roughness=0.3,
                metallic=1.0)
    return _smart(
        "Scorched metal",
        layer("Steel", graph("brushed_aluminium")),
        layer("Heat tint", heat, {"start": 0, "effects": [
            generator("thin areas", opacity=0.6),
            generator("grunge", op="multiply"), _touch()]}, opacity=0.5),
        layer("Soot", soot, {"start": 0, "effects": [
            generator("grunge"),
            generator("cavity dirt", op="max"), _touch()]}, opacity=0.85))


def cracked_plaster():
    paint = flat("White paint", base_color=[0.88, 0.87, 0.83],
                 roughness=0.8, metallic=0.0)
    return _smart(
        "Peeling plaster",
        layer("Bricks", graph("brick_wall"), scale=2),
        layer("Plaster", graph("stucco"), {"start": 1, "effects": [
            generator("grunge", op="subtract", opacity=0.6),
            generator("edge wear", op="subtract"), _touch()]}),
        layer("Paint", paint, {"start": 1, "effects": [
            generator("grunge", op="subtract", opacity=0.8),
            generator("edge wear", op="subtract"), _touch()]},
              opacity=0.9))


NEW_SMART = {
    "edge_worn_gunmetal": edge_worn_gunmetal,
    "chipped_blue_paint": chipped_blue_paint,
    "oxidized_copper": oxidized_copper,
    "dusty_plastic": dusty_plastic,
    "dirty_rubber": dirty_rubber,
    "worn_painted_wood": worn_painted_wood,
    "mossy_stone": mossy_stone,
    "weathered_concrete": weathered_concrete,
    "worn_gold_leaf": worn_gold_leaf,
    "muddy_leather": muddy_leather,
    "scorched_metal": scorched_metal,
    "peeling_plaster": cracked_plaster,
}


SMART = {
    "worn_red_paint": worn_red_paint,
    "rusty_iron": rusty_iron,
    "whitewashed_bricks": painted_bricks,
    **NEW_SMART,
}


def main(argv):
    out = Path(argv[1]) if len(argv) > 1 else OUT
    out.mkdir(parents=True, exist_ok=True)
    for name, build in SMART.items():
        text = json.dumps(build(), indent=2) + "\n"
        mat.check_smart_material(text)
        path = out / (name + ".json")
        path.write_text(text)
        print(path)


if __name__ == "__main__":
    main(sys.argv)
