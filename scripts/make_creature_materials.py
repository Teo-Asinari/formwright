#!/usr/bin/env python3
"""Writes the creature materials in resources/materials: eldritch flesh,
chitin, suckers, slime and eyes, and surreal-cartoon toy surfaces.

Each material is a small program building a formwright.material/1 graph. Unlike
make_example_materials.py this needs no compiled module: it writes the JSON
directly, in the same form, so it runs anywhere:

    python3 scripts/make_creature_materials.py

formwright_cli --material renders any of them headless for review, and
material.gpu_graph checks every shipped material on the CPU and the GPU.
"""
import json
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "resources" / "materials"


class Graph:
    def __init__(self, name, size=1024):
        self.name, self.size = name, size
        self.nodes, self.outputs = [], {}

    def node(self, type_, **kw):
        nid = f"{type_}_{len(self.nodes) + 1}"
        inputs = {k: v for k, v in kw.items() if isinstance(v, Node)}
        params = {k: v for k, v in kw.items() if not isinstance(v, Node)}
        entry = {"id": nid, "type": type_}
        if params:
            entry["params"] = dict(sorted(params.items()))
        if inputs:
            entry["inputs"] = {k: v.id for k, v in sorted(inputs.items())}
        self.nodes.append(entry)
        return Node(nid)

    def output(self, channel, node):
        self.outputs[channel] = node.id

    def json(self):
        lines = [
            "{",
            '  "format": "formwright.material/1",',
            f'  "name": {json.dumps(self.name)},',
            f'  "size": {self.size},',
            '  "nodes": [',
        ]
        lines.append(",\n".join("    " + json.dumps(n) for n in self.nodes))
        lines.append("  ],")
        lines.append('  "outputs": ' +
                     json.dumps(dict(sorted(self.outputs.items()))))
        lines.append("}")
        return "\n".join(lines) + "\n"


class Node:
    def __init__(self, id_):
        self.id = id_


def finish(g, color, rough, height, metal=0.0, depth=0.015):
    """The usual outputs: colour, roughness, height, its normal, metallic."""
    g.output("base_color", color)
    g.output("roughness", rough)
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=depth))
    g.output("metallic", g.node("uniform", color=[metal]))
    return g


# --- eldritch ---------------------------------------------------------------

def veined_flesh():
    g = Graph("Veined flesh")
    mottle = g.node("perlin_noise", scale=5, octaves=6, seed=31)
    bend = g.node("perlin_noise", scale=3, octaves=4, seed=32)
    # Veins: cell borders, bent by noise so none runs straight.
    borders = g.node("cells", scale=7, mode="edges", edge_width=0.1,
                     seed=33)
    veins = g.node("warp", input=borders, gradient=bend, intensity=0.6)
    veins = g.node("blur", input=veins, radius=0.0015)
    fine = g.node("cells", scale=20, mode="edges", edge_width=0.08, seed=34)
    fine = g.node("warp", input=fine, gradient=mottle, intensity=0.4)
    veins = g.node("blend", foreground=fine, background=veins,
                   mode="lighten", opacity=0.55)
    flesh = g.node("gradient_map", input=mottle, stops=[
        0.0, 0.42, 0.08, 0.10,
        0.5, 0.70, 0.24, 0.24,
        1.0, 0.86, 0.48, 0.42])
    vein_color = g.node("uniform", color=[0.22, 0.06, 0.24])
    color = g.node("blend", foreground=vein_color, background=flesh,
                   mask=veins, opacity=0.85)
    rough = g.node("levels", input=mottle, out_low=0.22, out_high=0.42)
    height = g.node("blend", foreground=veins, background=g.node(
        "levels", input=mottle, out_low=0.45, out_high=0.55),
        mode="add", opacity=0.35)
    return finish(g, color, rough, height, depth=0.012)


def pallid_skin():
    g = Graph("Pallid wet skin")
    tone = g.node("perlin_noise", scale=4, octaves=5, seed=41)
    pores = g.node("cells", scale=70, mode="f1", seed=42)
    pores = g.node("histogram_scan", input=pores, position=0.9,
                   contrast=0.7)
    wrinkles = g.node("perlin_noise", scale=10, octaves=3, seed=43)
    wrinkles = g.node("transform", input=wrinkles, scale=[1, 5])
    skin = g.node("gradient_map", input=tone, stops=[
        0.0, 0.62, 0.66, 0.58,
        0.6, 0.78, 0.78, 0.70,
        1.0, 0.86, 0.80, 0.76])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.48, 0.46, 0.44]), background=skin, mask=g.node(
            "invert", input=pores), opacity=0.5)
    rough = g.node("blend", foreground=g.node("invert", input=pores),
                   background=g.node("levels", input=tone, out_low=0.18,
                                     out_high=0.3), mode="add", opacity=0.25)
    height = g.node("blend", foreground=wrinkles, background=pores,
                    mode="multiply", opacity=0.3)
    return finish(g, color, rough, height, depth=0.008)


def chitin_plates():
    g = Graph("Chitin plates")
    plates = g.node("cells", scale=7, mode="f2_f1", jitter=0.85, seed=51)
    # f2 - f1 is 0 on a seam: the plates are the 88% that comes out white.
    seams = g.node("histogram_scan", input=plates, position=0.88,
                   contrast=0.85)
    dome = g.node("cells", scale=7, mode="f1", jitter=0.85, seed=51)
    dome = g.node("invert", input=dome)
    tint = g.node("cells", scale=7, mode="value", jitter=0.85, seed=51)
    grain = g.node("perlin_noise", scale=40, octaves=3, seed=52)
    shell = g.node("gradient_map", input=g.node(
        "blend", foreground=grain, background=tint, mode="overlay",
        opacity=0.4), stops=[
        0.0, 0.10, 0.04, 0.03,
        0.5, 0.28, 0.10, 0.06,
        1.0, 0.45, 0.22, 0.10])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.03, 0.02, 0.02]), background=shell, mask=g.node(
            "invert", input=seams))
    rough = g.node("blend", foreground=g.node("uniform", color=[0.7]),
                   background=g.node("levels", input=grain, out_low=0.1,
                                     out_high=0.22),
                   mask=g.node("invert", input=seams))
    height = g.node("blend", foreground=dome, background=seams,
                    mode="multiply")
    return finish(g, color, rough, height, depth=0.02)


def sucker_skin():
    g = Graph("Sucker skin")
    tone = g.node("perlin_noise", scale=5, octaves=5, seed=61)
    cups = g.node("cells", scale=9, mode="f1", jitter=0.6, seed=62)
    rim = g.node("histogram_scan", input=g.node("invert", input=cups),
                 position=0.32, contrast=0.9)
    hole = g.node("histogram_scan", input=g.node("invert", input=cups),
                  position=0.12, contrast=0.9)
    skin = g.node("gradient_map", input=tone, stops=[
        0.0, 0.22, 0.08, 0.26,
        0.6, 0.42, 0.16, 0.40,
        1.0, 0.55, 0.26, 0.48])
    cup = g.node("uniform", color=[0.86, 0.52, 0.58])
    color = g.node("blend", foreground=cup, background=skin, mask=rim)
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.30, 0.06, 0.12]), background=color, mask=hole)
    rough = g.node("levels", input=tone, out_low=0.2, out_high=0.35)
    height = g.node("blend", foreground=hole, background=rim,
                    mode="subtract", opacity=0.9)
    return finish(g, color, rough, height, depth=0.02)


def barnacle_crust():
    g = Graph("Barnacle crust")
    cones = g.node("cells", scale=16, mode="f1", jitter=1, seed=71)
    cones = g.node("invert", input=cones)
    craters = g.node("histogram_scan", input=cones, position=0.08,
                     contrast=0.9)
    grit = g.node("perlin_noise", scale=60, octaves=3, seed=72)
    crust = g.node("gradient_map", input=g.node(
        "blend", foreground=grit, background=cones, mode="overlay",
        opacity=0.6), stops=[
        0.0, 0.12, 0.13, 0.12,
        0.5, 0.48, 0.47, 0.42,
        1.0, 0.82, 0.80, 0.72])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.05, 0.06, 0.05]), background=crust, mask=craters)
    rough = g.node("levels", input=grit, out_low=0.7, out_high=0.95)
    height = g.node("blend", foreground=craters, background=cones,
                    mode="subtract", opacity=0.8)
    height = g.node("blend", foreground=grit, background=height,
                    mode="overlay", opacity=0.2)
    return finish(g, color, rough, height, depth=0.025)


def slime():
    g = Graph("Slime")
    flow = g.node("perlin_noise", scale=4, octaves=5, seed=81)
    pull = g.node("perlin_noise", scale=2, octaves=2, seed=82)
    # Drips: noise smeared downward.
    drip = g.node("directional_warp", input=flow, intensity_map=pull,
                  angle=90, intensity=0.12)
    blotch = g.node("histogram_scan", input=drip, position=0.45,
                    contrast=0.6)
    color = g.node("gradient_map", input=drip, stops=[
        0.0, 0.18, 0.26, 0.04,
        0.5, 0.48, 0.62, 0.10,
        1.0, 0.78, 0.86, 0.30])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.10, 0.14, 0.03]), background=color, mask=blotch, opacity=0.35)
    rough = g.node("levels", input=drip, out_low=0.03, out_high=0.12)
    height = g.node("blur", input=drip, radius=0.01)
    return finish(g, color, rough, height, depth=0.01)


def bruised_flesh():
    g = Graph("Bruised flesh")
    large = g.node("perlin_noise", scale=3, octaves=4, seed=91)
    small = g.node("perlin_noise", scale=12, octaves=4, seed=92)
    mix = g.node("blend", foreground=small, background=large,
                 mode="overlay", opacity=0.5)
    color = g.node("gradient_map", input=mix, stops=[
        0.0, 0.20, 0.08, 0.26,
        0.3, 0.42, 0.14, 0.30,
        0.55, 0.70, 0.32, 0.30,
        0.75, 0.68, 0.62, 0.28,
        1.0, 0.86, 0.66, 0.54])
    rough = g.node("levels", input=small, out_low=0.3, out_high=0.5)
    height = g.node("levels", input=mix, out_low=0.45, out_high=0.55)
    return finish(g, color, rough, height, depth=0.006)


def scales():
    g = Graph("Iridescent scales")
    edge = g.node("cells", scale=14, mode="f2_f1", jitter=0.25, seed=101)
    edge = g.node("histogram_scan", input=edge, position=0.85,
                  contrast=0.8)
    dome = g.node("invert", input=g.node(
        "cells", scale=14, mode="f1", jitter=0.25, seed=101))
    tint = g.node("cells", scale=14, mode="value", jitter=0.25, seed=101)
    sheen = g.node("perlin_noise", scale=3, octaves=3, seed=102)
    color = g.node("gradient_map", input=g.node(
        "blend", foreground=sheen, background=tint, mode="soft_light"),
        stops=[
        0.0, 0.05, 0.18, 0.20,
        0.4, 0.10, 0.40, 0.36,
        0.7, 0.36, 0.26, 0.50,
        1.0, 0.70, 0.62, 0.22])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.02, 0.04, 0.04]), background=color, mask=g.node(
            "invert", input=edge), opacity=0.8)
    rough = g.node("levels", input=sheen, out_low=0.12, out_high=0.3)
    height = g.node("blend", foreground=dome, background=edge,
                    mode="multiply")
    return finish(g, color, rough, height, metal=0.15, depth=0.018)


def wrinkled_membrane():
    g = Graph("Wrinkled membrane")
    folds = g.node("perlin_noise", scale=6, octaves=5, seed=111)
    folds = g.node("transform", input=folds, scale=[1, 6])
    bend = g.node("perlin_noise", scale=3, octaves=3, seed=112)
    folds = g.node("warp", input=folds, gradient=bend, intensity=1.5)
    tone = g.node("perlin_noise", scale=4, octaves=4, seed=113)
    color = g.node("gradient_map", input=g.node(
        "blend", foreground=folds, background=tone, mode="overlay",
        opacity=0.5), stops=[
        0.0, 0.46, 0.18, 0.22,
        0.5, 0.78, 0.48, 0.48,
        1.0, 0.94, 0.74, 0.66])
    rough = g.node("levels", input=tone, out_low=0.25, out_high=0.4)
    return finish(g, color, rough, folds, depth=0.012)


def eye_cluster():
    g = Graph("Eye cluster")
    eyes = g.node("cells", scale=6, mode="f1", jitter=0.7, seed=121)
    near = g.node("invert", input=eyes)
    white = g.node("histogram_scan", input=near, position=0.36,
                   contrast=0.95)
    iris = g.node("histogram_scan", input=near, position=0.2,
                  contrast=0.95)
    pupil = g.node("histogram_scan", input=near, position=0.08,
                   contrast=0.95)
    hue = g.node("cells", scale=6, mode="value", jitter=0.7, seed=121)
    flesh = g.node("gradient_map", input=g.node(
        "perlin_noise", scale=8, octaves=4, seed=122), stops=[
        0.0, 0.28, 0.06, 0.08,
        1.0, 0.55, 0.20, 0.20])
    iris_color = g.node("gradient_map", input=hue, stops=[
        0.0, 0.85, 0.62, 0.05,
        0.5, 0.75, 0.10, 0.08,
        1.0, 0.20, 0.70, 0.40])
    sclera = g.node("gradient_map", input=near, stops=[
        0.0, 0.80, 0.50, 0.45,
        1.0, 0.95, 0.92, 0.84])
    color = g.node("blend", foreground=sclera, background=flesh, mask=white)
    color = g.node("blend", foreground=iris_color, background=color,
                   mask=iris)
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.01, 0.01, 0.01]), background=color, mask=pupil)
    rough = g.node("blend", foreground=g.node("uniform", color=[0.05]),
                   background=g.node("uniform", color=[0.45]), mask=white)
    height = g.node("blend", foreground=near, background=white,
                    mode="multiply")
    return finish(g, color, rough, height, depth=0.02)


# --- surreal cartoon --------------------------------------------------------

def polka_dots():
    g = Graph("Polka-dot toy")
    dots = g.node("shape", kind="disc", size=0.55, tiles=8)
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.97, 0.95, 0.88]), background=g.node("uniform", color=[
            0.86, 0.08, 0.12]), mask=dots)
    rough = g.node("uniform", color=[0.18])
    height = g.node("levels", input=dots, out_low=0.5, out_high=0.53)
    return finish(g, color, rough, height, depth=0.004)


def candy_stripes():
    g = Graph("Candy stripes")
    # Upright stripes slid sideways by v, exactly one stripe over the
    # image: diagonal, and still tiling.
    ramp = g.node("transform", input=g.node("gradient", angle=0,
                                            mode="linear"), tiles=6)
    along = g.node("gradient", angle=90, mode="linear")
    ramp = g.node("directional_warp", input=ramp, intensity_map=along,
                  angle=0, intensity=1.0 / 6.0)
    stripes = g.node("threshold", input=ramp, value=0.5)
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.96, 0.94, 0.92]), background=g.node("uniform", color=[
            0.88, 0.06, 0.16]), mask=stripes)
    rough = g.node("uniform", color=[0.12])
    height = g.node("levels", input=g.node("blur", input=stripes,
                                           radius=0.004),
                    out_low=0.5, out_high=0.52)
    return finish(g, color, rough, height, depth=0.003)


def harlequin():
    g = Graph("Harlequin diamonds")
    check = g.node("checker", tiles=6)
    check = g.node("transform", input=check, rotation=45, scale=[1, 1.6])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.34, 0.10, 0.42]), background=g.node("uniform", color=[
            0.52, 0.72, 0.18]), mask=check)
    rough = g.node("uniform", color=[0.35])
    height = g.node("uniform", color=[0.5])
    return finish(g, color, rough, height, depth=0.001)


def plasticine():
    g = Graph("Plasticine thumbprints")
    field = g.node("perlin_noise", scale=3, octaves=3, seed=131)
    rings = g.node("quantize", input=field, steps=14)
    ridges = g.node("edge_detect", input=rings, width=0.003, contrast=6)
    ridges = g.node("blur", input=ridges, radius=0.001)
    lumps = g.node("perlin_noise", scale=5, octaves=4, seed=132)
    color = g.node("gradient_map", input=lumps, stops=[
        0.0, 0.18, 0.55, 0.52,
        1.0, 0.30, 0.70, 0.64])
    color = g.node("blend", foreground=g.node("uniform", color=[
        0.10, 0.35, 0.33]), background=color, mask=ridges, opacity=0.6)
    rough = g.node("levels", input=lumps, out_low=0.55, out_high=0.7)
    height = g.node("blend", foreground=ridges, background=g.node(
        "levels", input=lumps, out_low=0.4, out_high=0.6),
        mode="subtract", opacity=0.3)
    return finish(g, color, rough, height, depth=0.01)


def cel_paint():
    g = Graph("Sickly cel paint")
    blobs = g.node("perlin_noise", scale=4, octaves=3, seed=141)
    bands = g.node("quantize", input=blobs, steps=3)
    color = g.node("gradient_map", input=bands, stops=[
        0.0, 0.42, 0.52, 0.28,
        0.5, 0.66, 0.78, 0.44,
        1.0, 0.90, 0.92, 0.66])
    rough = g.node("uniform", color=[0.55])
    height = g.node("uniform", color=[0.5])
    return finish(g, color, rough, height, depth=0.001)


def felt_plush():
    g = Graph("Felt plush")
    fibres = g.node("white_noise", scale=512, seed=151)
    fibres = g.node("blur", input=fibres, radius=0.0012)
    fuzz = g.node("perlin_noise", scale=24, octaves=4, seed=152)
    tone = g.node("blend", foreground=fibres, background=fuzz,
                  mode="overlay", opacity=0.6)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.52, 0.36, 0.06,
        1.0, 0.86, 0.66, 0.20])
    rough = g.node("uniform", color=[0.96])
    return finish(g, color, rough, tone, depth=0.004)


MATERIALS = {
    "veined_flesh": veined_flesh,
    "pallid_wet_skin": pallid_skin,
    "chitin_plates": chitin_plates,
    "sucker_skin": sucker_skin,
    "barnacle_crust": barnacle_crust,
    "slime": slime,
    "bruised_flesh": bruised_flesh,
    "iridescent_scales": scales,
    "wrinkled_membrane": wrinkled_membrane,
    "eye_cluster": eye_cluster,
    "polka_dot_toy": polka_dots,
    "candy_stripes": candy_stripes,
    "harlequin_diamonds": harlequin,
    "plasticine_thumbprints": plasticine,
    "sickly_cel_paint": cel_paint,
    "felt_plush": felt_plush,
}


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    for stem, build in MATERIALS.items():
        (OUT / f"{stem}.json").write_text(build().json())
        print(f"wrote {stem}.json")


if __name__ == "__main__":
    main()
