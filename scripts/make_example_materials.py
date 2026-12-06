#!/usr/bin/env python3
"""Writes the example procedural materials in resources/materials.

Each material is a program: it builds a graph through _andcc_material and
saves the JSON the viewport and formwright_cli --material read. Run with the
build directory on PYTHONPATH:

    PYTHONPATH=build python3 scripts/make_example_materials.py

Materials that read baked maps ("input" nodes named curvature or
ambient_occlusion) fall back to a flat gray without them, so each still
renders on its own as a swatch.
"""
import sys
from pathlib import Path

import _andcc_material as mat

OUT = Path(__file__).resolve().parent.parent / "resources" / "materials"


def rusted_steel():
    g = mat.Graph("Rusted steel", size=1024)
    clouds = g.node("perlin_noise", scale=3, octaves=6, seed=4)
    bend = g.node("perlin_noise", scale=6, octaves=3, seed=11)
    grain = g.node("perlin_noise", scale=48, octaves=3, seed=9)
    pits = g.node("cells", scale=40, mode="f1", seed=2)
    curvature = g.node("input", name="curvature", default=0.5)
    occlusion = g.node("input", name="ambient_occlusion", default=1.0)
    # Rust starts on exposed edges and in crevices, and spreads where the
    # clouds say.
    exposure = g.node("blend", foreground=curvature, background=clouds,
                      mode="overlay", opacity=0.8)
    exposure = g.node("blend", foreground=g.node("invert", input=occlusion),
                      background=exposure, mode="add", opacity=0.5)
    breakup = g.node("warp", input=exposure, gradient=bend, intensity=0.4)
    rust = g.node("histogram_scan", input=breakup, position=0.4,
                  contrast=0.7)
    tone = g.node("blend", foreground=grain, background=clouds,
                  mode="overlay", opacity=0.5)
    rust_color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.16, 0.05, 0.02,
        0.5, 0.4, 0.15, 0.05,
        1.0, 0.6, 0.32, 0.12])
    steel = g.node("uniform", color=[0.56, 0.57, 0.58])
    brushed = g.node("transform", input=grain, scale=[1, 8])
    steel = g.node("blend", foreground=brushed, background=steel,
                   mode="overlay", opacity=0.2)
    g.output("base_color", g.node("blend", foreground=rust_color,
                                  background=steel, mask=rust))
    g.output("metallic", g.node("invert", input=rust))
    g.output("roughness", g.node("levels", input=g.node(
        "blend", foreground=grain, background=rust, mode="add",
        opacity=0.15), out_low=0.28, out_high=0.9))
    pitted = g.node("histogram_scan", input=g.node("invert", input=pits),
                    position=0.08, contrast=0.6)
    height = g.node("blend", foreground=pitted, background=g.node(
        "levels", input=rust, out_low=0.5, out_high=0.56),
        mode="subtract", opacity=0.1)
    height = g.node("blend", foreground=grain, background=height,
                    mask=rust, mode="overlay", opacity=0.3)
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=0.02))
    return g


def worn_painted_metal():
    g = mat.Graph("Worn painted metal", size=1024)
    curvature = g.node("input", name="curvature", default=0.5)
    occlusion = g.node("input", name="ambient_occlusion", default=1.0)
    noise = g.node("perlin_noise", scale=6, octaves=6, seed=12)
    fine = g.node("perlin_noise", scale=64, octaves=2, seed=3)
    # Edge wear: convex edges, broken up by noise, the classic smart mask.
    edges = g.node("histogram_scan", input=curvature, position=0.45,
                   contrast=0.8)
    breakup = g.node("blend", foreground=noise, background=edges,
                     mode="multiply")
    wear = g.node("histogram_scan", input=g.node(
        "slope_blur", input=breakup, slope=fine, intensity=0.01),
        position=0.6, contrast=0.7)
    # Dirt: cavities, from the occlusion map.
    dirt = g.node("histogram_scan", input=g.node("invert", input=occlusion),
                  position=0.3, contrast=0.4)
    paint = g.node("uniform", color=[0.55, 0.08, 0.05])
    metal = g.node("uniform", color=[0.62, 0.62, 0.6])
    grime = g.node("uniform", color=[0.12, 0.1, 0.08])
    base = g.node("blend", foreground=metal, background=paint, mask=wear)
    g.output("base_color", g.node("blend", foreground=grime, background=base,
                                  mask=dirt, mode="multiply", opacity=0.8))
    g.output("metallic", wear)
    g.output("roughness", g.node("levels", input=g.node(
        "blend", foreground=dirt, background=g.node("invert", input=wear),
        mode="lighten"), out_low=0.25, out_high=0.7))
    height = g.node("levels", input=g.node("invert", input=wear),
                    out_low=0.4, out_high=0.5)
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=0.01))
    return g


def brick_wall():
    g = mat.Graph("Brick wall", size=1024)
    bricks = g.node("tile", columns=4, rows=12, offset=0.5, gap=0.012,
                    bevel=0.01, height_variation=0.25, seed=7)
    per_brick = g.node("tile", columns=4, rows=12, offset=0.5, gap=0.012,
                       output="random", seed=7)
    rough = g.node("perlin_noise", scale=24, octaves=4, seed=5)
    chips = g.node("histogram_scan", input=g.node(
        "perlin_noise", scale=10, octaves=5, seed=21), position=0.12,
        contrast=0.8)
    height = g.node("blend", foreground=rough, background=g.node(
        "blend", foreground=chips, background=bricks, mode="subtract",
        opacity=0.35), mode="overlay", opacity=0.3)
    brick_color = g.node("gradient_map", input=per_brick, stops=[
        0.0, 0.36, 0.12, 0.07,
        0.5, 0.52, 0.2, 0.11,
        1.0, 0.62, 0.3, 0.18])
    brick_color = g.node("blend", foreground=rough, background=brick_color,
                         mode="soft_light", opacity=0.5)
    mortar = g.node("uniform", color=[0.62, 0.6, 0.55])
    mask = g.node("histogram_scan", input=bricks, position=0.97,
                  contrast=0.9)
    occlusion = g.node("ambient_occlusion", input=height, radius=0.02)
    color = g.node("blend", foreground=brick_color, background=mortar,
                   mask=mask)
    g.output("base_color", g.node("blend", foreground=occlusion,
                                  background=color, mode="multiply",
                                  opacity=0.6))
    g.output("roughness", g.node("levels", input=rough, out_low=0.7,
                                 out_high=0.95))
    g.output("metallic", g.node("uniform", color=[0.0]))
    g.output("height", height)
    g.output("ambient_occlusion", occlusion)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=0.015))
    return g


def concrete():
    g = mat.Graph("Concrete", size=1024)
    base = g.node("perlin_noise", scale=4, octaves=7, persistence=0.55,
                  seed=31)
    speckle = g.node("white_noise", scale=512, seed=2)
    pits = g.node("histogram_scan", input=g.node("invert", input=g.node(
        "cells", scale=60, mode="f1", seed=8)), position=0.06, contrast=0.85)
    stains = g.node("histogram_scan", input=g.node(
        "directional_warp", input=g.node("perlin_noise", scale=5, seed=14),
        intensity_map=base, angle=90, intensity=0.08), position=0.35,
        contrast=0.3)
    gray = g.node("levels", input=g.node(
        "blend", foreground=speckle, background=base, mode="overlay",
        opacity=0.25), out_low=0.42, out_high=0.62)
    color = g.node("gradient_map", input=gray, stops=[
        0.0, 0.3, 0.3, 0.29, 1.0, 0.68, 0.67, 0.64])
    color = g.node("blend", foreground=g.node("uniform",
                   color=[0.25, 0.23, 0.2]), background=color, mask=stains,
                   mode="multiply", opacity=0.5)
    height = g.node("blend", foreground=pits, background=gray,
                    mode="subtract", opacity=0.3)
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=speckle, out_low=0.78,
                                 out_high=0.95))
    g.output("metallic", g.node("uniform", color=[0.0]))
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=0.01))
    return g


def wood_planks():
    g = mat.Graph("Wood planks", size=1024)
    planks = g.node("tile", columns=1, rows=6, offset=0.37, gap=0.006,
                    bevel=0.006, height_variation=0.0, seed=3)
    per_plank = g.node("tile", columns=1, rows=6, offset=0.37, gap=0.006,
                       output="random", seed=3)
    # Grain: noise stretched along the planks, bent by a slower noise, then
    # banded into rings.
    grain = g.node("transform", input=g.node(
        "perlin_noise", scale=4, octaves=4, seed=17), scale=[1, 12])
    grain = g.node("warp", input=grain, gradient=g.node(
        "perlin_noise", scale=3, octaves=3, seed=5), intensity=0.6)
    rings = g.node("levels", input=g.node("quantize", input=grain, steps=9),
                   gamma=0.8)
    rings = g.node("blend", foreground=grain, background=rings,
                   mode="overlay", opacity=0.7)
    tone = g.node("blend", foreground=per_plank, background=rings,
                  mode="soft_light", opacity=0.6)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.2, 0.1, 0.04,
        0.5, 0.42, 0.24, 0.11,
        1.0, 0.63, 0.43, 0.23])
    mask = g.node("threshold", input=planks, value=0.02)
    gaps = g.node("uniform", color=[0.05, 0.03, 0.02])
    g.output("base_color", g.node("blend", foreground=color,
                                  background=gaps, mask=mask))
    g.output("roughness", g.node("levels", input=rings, out_low=0.45,
                                 out_high=0.7))
    g.output("metallic", g.node("uniform", color=[0.0]))
    height = g.node("blend", foreground=rings, background=planks,
                    mode="multiply", opacity=0.08)
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=0.01))
    return g


def _metal(g, color, roughness_low, roughness_high, rough_source):
    g.output("base_color", color)
    g.output("metallic", g.node("uniform", color=[1.0]))
    g.output("roughness", g.node("levels", input=rough_source,
                                 out_low=roughness_low,
                                 out_high=roughness_high))


def _relief(g, height, intensity):
    g.output("height", height)
    g.output("normal", g.node("normal_from_height", input=height,
                              intensity=intensity))


def brushed_aluminium():
    g = mat.Graph("Brushed aluminium", size=1024)
    # Fine streaks: white noise stretched along u, with slower variation in
    # how hard each band was brushed.
    streaks = g.node("transform", input=g.node(
        "white_noise", scale=256, seed=4), scale=[0.02, 1])
    bands = g.node("transform", input=g.node(
        "perlin_noise", scale=16, octaves=3, seed=41), scale=[0.05, 1])
    brushed = g.node("blend", foreground=streaks, background=bands,
                     mode="overlay", opacity=0.8)
    brushed = g.node("levels", input=brushed, in_low=0.2, in_high=0.8)
    color = g.node("gradient_map", input=brushed, stops=[
        0.0, 0.72, 0.73, 0.75, 1.0, 0.94, 0.94, 0.95])
    _metal(g, color, 0.2, 0.42, brushed)
    _relief(g, g.node("levels", input=brushed, out_low=0.47, out_high=0.53),
            0.006)
    return g


def polished_gold():
    g = mat.Graph("Polished gold", size=1024)
    smudge = g.node("perlin_noise", scale=3, octaves=5, seed=52)
    micro = g.node("perlin_noise", scale=80, octaves=2, seed=7)
    tone = g.node("blend", foreground=micro, background=smudge,
                  mode="overlay", opacity=0.3)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.9, 0.66, 0.28, 1.0, 1.0, 0.8, 0.4])
    _metal(g, color, 0.08, 0.22, tone)
    _relief(g, g.node("levels", input=micro, out_low=0.495, out_high=0.505),
            0.002)
    return g


def copper_patina():
    g = mat.Graph("Copper patina", size=1024)
    curvature = g.node("input", name="curvature", default=0.5)
    occlusion = g.node("input", name="ambient_occlusion", default=1.0)
    clouds = g.node("perlin_noise", scale=4, octaves=6, seed=63)
    blotch = g.node("warp", input=clouds, gradient=g.node(
        "perlin_noise", scale=7, octaves=3, seed=2), intensity=0.5)
    # Verdigris gathers in hollows and away from worn edges.
    hollows = g.node("blend", foreground=g.node("invert", input=occlusion),
                     background=blotch, mode="add", opacity=0.6)
    hollows = g.node("blend", foreground=curvature, background=hollows,
                     mode="subtract", opacity=0.4)
    patina = g.node("histogram_scan", input=hollows, position=0.45,
                    contrast=0.55)
    copper = g.node("gradient_map", input=clouds, stops=[
        0.0, 0.78, 0.45, 0.36, 1.0, 0.95, 0.64, 0.54])
    green = g.node("gradient_map", input=g.node(
        "perlin_noise", scale=24, octaves=4, seed=9), stops=[
        0.0, 0.2, 0.42, 0.36, 1.0, 0.42, 0.66, 0.56])
    g.output("base_color", g.node("blend", foreground=green,
                                  background=copper, mask=patina))
    g.output("metallic", g.node("invert", input=patina))
    g.output("roughness", g.node("levels", input=patina, out_low=0.3,
                                 out_high=0.85))
    _relief(g, g.node("levels", input=g.node(
        "blend", foreground=g.node("perlin_noise", scale=40, seed=3),
        background=patina, mode="overlay", opacity=0.4),
        out_low=0.45, out_high=0.55), 0.01)
    return g


def cast_iron():
    g = mat.Graph("Cast iron", size=1024)
    sand = g.node("white_noise", scale=384, seed=12)
    lumps = g.node("perlin_noise", scale=20, octaves=4, seed=21)
    surface = g.node("blend", foreground=sand, background=lumps,
                     mode="overlay", opacity=0.5)
    color = g.node("gradient_map", input=surface, stops=[
        0.0, 0.2, 0.2, 0.21, 1.0, 0.36, 0.36, 0.37])
    _metal(g, color, 0.55, 0.8, surface)
    _relief(g, g.node("levels", input=surface, out_low=0.4, out_high=0.6),
            0.012)
    return g


def galvanized_steel():
    g = mat.Graph("Galvanized steel", size=1024)
    spangle = g.node("cells", scale=10, mode="value", seed=33)
    edges = g.node("cells", scale=10, mode="edges", edge_width=0.03, seed=33)
    sheen = g.node("perlin_noise", scale=6, octaves=4, seed=5)
    tone = g.node("blend", foreground=sheen, background=spangle,
                  mode="soft_light", opacity=0.5)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.58, 0.6, 0.62, 1.0, 0.8, 0.82, 0.84])
    _metal(g, color, 0.25, 0.55, tone)
    _relief(g, g.node("levels", input=g.node("invert", input=edges),
                      out_low=0.49, out_high=0.51), 0.004)
    return g


def chrome():
    g = mat.Graph("Chrome", size=512)
    haze = g.node("perlin_noise", scale=5, octaves=4, seed=71)
    color = g.node("uniform", color=[0.78, 0.79, 0.8])
    _metal(g, color, 0.03, 0.08, haze)
    _relief(g, g.node("uniform", color=[0.5]), 0.0)
    return g


def cobblestone():
    g = mat.Graph("Cobblestone", size=1024)
    edges = g.node("cells", scale=7, mode="edges", edge_width=0.12,
                   jitter=0.8, seed=81)
    ids = g.node("cells", scale=7, mode="value", jitter=0.8, seed=81)
    rough = g.node("perlin_noise", scale=28, octaves=5, seed=4)
    stones = g.node("histogram_scan", input=g.node("invert", input=edges),
                    position=0.5, contrast=0.8)
    domes = g.node("blur", input=stones, radius=0.02)
    height = g.node("blend", foreground=rough, background=domes,
                    mode="overlay", opacity=0.35)
    stone_color = g.node("gradient_map", input=ids, stops=[
        0.0, 0.33, 0.31, 0.29, 0.5, 0.45, 0.42, 0.38,
        1.0, 0.56, 0.52, 0.46])
    stone_color = g.node("blend", foreground=rough, background=stone_color,
                         mode="soft_light", opacity=0.6)
    dirt = g.node("uniform", color=[0.17, 0.14, 0.11])
    occlusion = g.node("ambient_occlusion", input=height, radius=0.03)
    color = g.node("blend", foreground=stone_color, background=dirt,
                   mask=stones)
    g.output("base_color", g.node("blend", foreground=occlusion,
                                  background=color, mode="multiply",
                                  opacity=0.5))
    g.output("roughness", g.node("levels", input=g.node(
        "invert", input=stones), out_low=0.7, out_high=0.95))
    g.output("metallic", g.node("uniform", color=[0.0]))
    g.output("ambient_occlusion", occlusion)
    _relief(g, height, 0.02)
    return g


def marble():
    g = mat.Graph("Marble", size=1024)
    base = g.node("perlin_noise", scale=3, octaves=6, seed=91)
    flow = g.node("warp", input=g.node("perlin_noise", scale=2, octaves=3,
                                       persistence=0.4, seed=17),
                  gradient=g.node("perlin_noise", scale=3, octaves=3,
                                  seed=23), intensity=0.6)
    # Veins where the warped noise crosses its middle: 1 - 2|n - 0.5|,
    # sharpened.
    above = g.node("math", a=flow, op="subtract", value=0.5)
    below = g.node("math", a=g.node("invert", input=flow), op="subtract",
                   value=0.5)
    distance = g.node("math", a=above, b=below, op="max")
    veins = g.node("levels", input=g.node("invert", input=g.node(
        "math", a=distance, op="multiply", value=2.0)), in_low=0.93,
        in_high=1.0, gamma=0.7)
    soft = g.node("blur", input=veins, radius=0.002)
    cloud = g.node("gradient_map", input=base, stops=[
        0.0, 0.84, 0.83, 0.8, 1.0, 0.96, 0.95, 0.93])
    vein_color = g.node("uniform", color=[0.4, 0.39, 0.4])
    g.output("base_color", g.node("blend", foreground=vein_color,
                                  background=cloud, mask=soft,
                                  opacity=0.85))
    g.output("roughness", g.node("levels", input=soft, out_low=0.08,
                                 out_high=0.2))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("uniform", color=[0.5]), 0.0)
    return g


def granite():
    g = mat.Graph("Granite", size=1024)
    grains = g.node("cells", scale=90, mode="value", jitter=1.0, seed=101)
    speck = g.node("white_noise", scale=512, seed=6)
    mix = g.node("blend", foreground=speck, background=grains,
                 mode="overlay", opacity=0.5)
    color = g.node("gradient_map", input=mix, stops=[
        0.0, 0.1, 0.1, 0.1, 0.35, 0.36, 0.33, 0.32,
        0.7, 0.62, 0.55, 0.52, 1.0, 0.86, 0.84, 0.82])
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=mix, out_low=0.2,
                                 out_high=0.45))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("levels", input=mix, out_low=0.49, out_high=0.51),
            0.004)
    return g


def sandstone():
    g = mat.Graph("Sandstone", size=1024)
    layers = g.node("warp", input=g.node("gradient", angle=90,
                                         mode="linear"),
                    gradient=g.node("perlin_noise", scale=3, octaves=4,
                                    seed=111), intensity=0.3)
    bands = g.node("transform", input=layers, tiles=6)
    grain = g.node("white_noise", scale=512, seed=13)
    erosion = g.node("perlin_noise", scale=10, octaves=6, seed=17)
    tone = g.node("blend", foreground=erosion, background=bands,
                  mode="soft_light", opacity=0.7)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.62, 0.42, 0.27, 0.5, 0.76, 0.58, 0.4, 1.0, 0.86, 0.72, 0.54])
    color = g.node("blend", foreground=grain, background=color,
                   mode="overlay", opacity=0.15)
    height = g.node("blend", foreground=grain, background=g.node(
        "slope_blur", input=tone, slope=erosion, intensity=0.02),
        mode="overlay", opacity=0.3)
    g.output("base_color", color)
    g.output("roughness", g.node("uniform", color=[0.9]))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, height, 0.012)
    return g


def slate_tiles():
    g = mat.Graph("Slate tiles", size=1024)
    tiles = g.node("tile", columns=4, rows=6, offset=0.5, gap=0.01,
                   bevel=0.004, height_variation=0.4, seed=121)
    per_tile = g.node("tile", columns=4, rows=6, offset=0.5, gap=0.01,
                      output="random", seed=121)
    flakes = g.node("directional_warp", input=g.node(
        "perlin_noise", scale=12, octaves=5, seed=2), intensity_map=g.node(
        "perlin_noise", scale=5, seed=8), angle=0, intensity=0.05)
    slate = g.node("gradient_map", input=g.node(
        "blend", foreground=flakes, background=per_tile, mode="overlay",
        opacity=0.6), stops=[0.0, 0.14, 0.15, 0.17, 1.0, 0.3, 0.32, 0.35])
    mask = g.node("histogram_scan", input=tiles, position=0.97,
                  contrast=0.9)
    grout = g.node("uniform", color=[0.4, 0.39, 0.37])
    height = g.node("blend", foreground=flakes, background=tiles,
                    mode="overlay", opacity=0.25)
    g.output("base_color", g.node("blend", foreground=slate,
                                  background=grout, mask=mask))
    g.output("roughness", g.node("levels", input=flakes, out_low=0.5,
                                 out_high=0.75))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, height, 0.014)
    return g


def ceramic_tiles():
    g = mat.Graph("Ceramic tiles", size=1024)
    tiles = g.node("tile", columns=6, rows=6, offset=0.0, gap=0.012,
                   bevel=0.012, height_variation=0.0, seed=131)
    per_tile = g.node("tile", columns=6, rows=6, offset=0.0, gap=0.012,
                      output="random", seed=131)
    glaze = g.node("perlin_noise", scale=18, octaves=3, seed=4)
    tone = g.node("blend", foreground=glaze, background=per_tile,
                  mode="soft_light", opacity=0.3)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.62, 0.78, 0.8, 1.0, 0.75, 0.88, 0.9])
    mask = g.node("histogram_scan", input=tiles, position=0.98,
                  contrast=0.9)
    grout = g.node("uniform", color=[0.82, 0.8, 0.76])
    g.output("base_color", g.node("blend", foreground=color,
                                  background=grout, mask=mask))
    g.output("roughness", g.node("levels", input=g.node(
        "invert", input=mask), out_low=0.06, out_high=0.8))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("blend", foreground=glaze, background=tiles,
                      mode="overlay", opacity=0.05), 0.012)
    return g


def terracotta():
    g = mat.Graph("Terracotta", size=1024)
    clay = g.node("perlin_noise", scale=6, octaves=6, seed=141)
    grit = g.node("white_noise", scale=512, seed=9)
    tone = g.node("blend", foreground=grit, background=clay,
                  mode="overlay", opacity=0.35)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.52, 0.24, 0.14, 1.0, 0.74, 0.4, 0.26])
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=tone, out_low=0.75,
                                 out_high=0.92))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("levels", input=tone, out_low=0.45, out_high=0.55),
            0.008)
    return g


def asphalt():
    g = mat.Graph("Asphalt", size=1024)
    stones = g.node("cells", scale=120, mode="f1", jitter=1.0, seed=151)
    aggregate = g.node("histogram_scan", input=g.node(
        "invert", input=stones), position=0.35, contrast=0.6)
    ids = g.node("cells", scale=120, mode="value", seed=151)
    wear = g.node("perlin_noise", scale=4, octaves=5, seed=3)
    tar = g.node("uniform", color=[0.05, 0.05, 0.05])
    rock = g.node("gradient_map", input=ids, stops=[
        0.0, 0.2, 0.2, 0.2, 1.0, 0.42, 0.41, 0.4])
    color = g.node("blend", foreground=rock, background=tar,
                   mask=aggregate)
    color = g.node("blend", foreground=wear, background=color,
                   mode="soft_light", opacity=0.4)
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=aggregate, out_low=0.78,
                                 out_high=0.95))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("levels", input=aggregate, out_low=0.4,
                      out_high=0.6), 0.01)
    return g


def stucco():
    g = mat.Graph("Stucco", size=1024)
    blobs = g.node("perlin_noise", scale=24, octaves=4, seed=161)
    trowel = g.node("slope_blur", input=g.node(
        "histogram_scan", input=blobs, position=0.55, contrast=0.6),
        slope=g.node("perlin_noise", scale=6, seed=7), intensity=0.02,
        mode="max")
    color = g.node("gradient_map", input=trowel, stops=[
        0.0, 0.78, 0.74, 0.66, 1.0, 0.9, 0.87, 0.8])
    g.output("base_color", color)
    g.output("roughness", g.node("uniform", color=[0.85]))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, trowel, 0.012)
    return g


def leather():
    g = mat.Graph("Leather", size=1024)
    pebble = g.node("cells", scale=40, mode="edges", edge_width=0.1,
                    jitter=1.0, seed=171)
    creases = g.node("blur", input=g.node("invert", input=pebble),
                     radius=0.003)
    tone = g.node("perlin_noise", scale=5, octaves=5, seed=2)
    color = g.node("gradient_map", input=g.node(
        "blend", foreground=creases, background=tone, mode="multiply",
        opacity=0.5), stops=[0.0, 0.1, 0.05, 0.025, 1.0, 0.42, 0.24, 0.12])
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=creases, out_low=0.6,
                                 out_high=0.42))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, creases, 0.015)
    return g


def fabric_weave():
    g = mat.Graph("Fabric weave", size=1024)
    warp_threads = g.node("transform", input=g.node(
        "gradient", angle=0, mode="mirror"), tiles=24)
    weft_threads = g.node("transform", input=g.node(
        "gradient", angle=90, mode="mirror"), tiles=24)
    checks = g.node("checker", tiles=24)
    weave = g.node("blend", foreground=warp_threads,
                   background=weft_threads, mask=checks)
    fuzz = g.node("white_noise", scale=512, seed=8)
    height = g.node("blend", foreground=fuzz, background=weave,
                    mode="overlay", opacity=0.2)
    color = g.node("gradient_map", input=height, stops=[
        0.0, 0.1, 0.16, 0.3, 1.0, 0.24, 0.34, 0.56])
    g.output("base_color", color)
    g.output("roughness", g.node("uniform", color=[0.92]))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, height, 0.006)
    return g


def rubber():
    g = mat.Graph("Rubber", size=512)
    tone = g.node("perlin_noise", scale=8, octaves=4, seed=181)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.06, 0.06, 0.06, 1.0, 0.11, 0.11, 0.11])
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=tone, out_low=0.62,
                                 out_high=0.78))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("levels", input=g.node(
        "white_noise", scale=512, seed=3), out_low=0.49, out_high=0.51),
        0.003)
    return g


def glossy_plastic():
    g = mat.Graph("Glossy plastic", size=512)
    tone = g.node("perlin_noise", scale=4, octaves=3, seed=191)
    color = g.node("gradient_map", input=tone, stops=[
        0.0, 0.08, 0.32, 0.62, 1.0, 0.1, 0.36, 0.68])
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=tone, out_low=0.12,
                                 out_high=0.2))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, g.node("uniform", color=[0.5]), 0.0)
    return g


def forest_ground():
    g = mat.Graph("Forest ground", size=1024)
    soil = g.node("perlin_noise", scale=8, octaves=6, seed=201)
    pebbles = g.node("histogram_scan", input=g.node(
        "invert", input=g.node("cells", scale=30, mode="f1", jitter=1.0,
                               seed=4)), position=0.25, contrast=0.6)
    pebbles = g.node("blend", foreground=g.node(
        "histogram_scan", input=g.node("perlin_noise", scale=6, seed=11),
        position=0.5, contrast=0.4), background=pebbles, mode="multiply")
    moss = g.node("histogram_scan", input=g.node(
        "perlin_noise", scale=5, octaves=5, seed=19), position=0.6,
        contrast=0.5)
    earth = g.node("gradient_map", input=soil, stops=[
        0.0, 0.1, 0.07, 0.04, 1.0, 0.28, 0.2, 0.12])
    stone = g.node("uniform", color=[0.45, 0.43, 0.4])
    green = g.node("gradient_map", input=soil, stops=[
        0.0, 0.12, 0.2, 0.05, 1.0, 0.28, 0.38, 0.1])
    color = g.node("blend", foreground=stone, background=earth,
                   mask=pebbles)
    color = g.node("blend", foreground=green, background=color, mask=moss)
    height = g.node("blend", foreground=pebbles, background=g.node(
        "levels", input=soil, out_low=0.4, out_high=0.6), mode="add",
        opacity=0.4)
    g.output("base_color", color)
    g.output("roughness", g.node("levels", input=pebbles, out_low=0.95,
                                 out_high=0.7))
    g.output("metallic", g.node("uniform", color=[0.0]))
    _relief(g, height, 0.016)
    return g


NEW_MATERIALS = {
    "brushed_aluminium": brushed_aluminium,
    "polished_gold": polished_gold,
    "copper_patina": copper_patina,
    "cast_iron": cast_iron,
    "galvanized_steel": galvanized_steel,
    "chrome": chrome,
    "cobblestone": cobblestone,
    "marble": marble,
    "granite": granite,
    "sandstone": sandstone,
    "slate_tiles": slate_tiles,
    "ceramic_tiles": ceramic_tiles,
    "terracotta": terracotta,
    "asphalt": asphalt,
    "stucco": stucco,
    "leather": leather,
    "fabric_weave": fabric_weave,
    "rubber": rubber,
    "glossy_plastic": glossy_plastic,
    "forest_ground": forest_ground,
}


MATERIALS = {
    "rusted_steel": rusted_steel,
    "worn_painted_metal": worn_painted_metal,
    "brick_wall": brick_wall,
    "concrete": concrete,
    "wood_planks": wood_planks,
    **NEW_MATERIALS,
}


def main(argv):
    out = Path(argv[1]) if len(argv) > 1 else OUT
    out.mkdir(parents=True, exist_ok=True)
    for name, build in MATERIALS.items():
        path = out / (name + ".json")
        build().save(path)
        print(path)


if __name__ == "__main__":
    main(sys.argv)
