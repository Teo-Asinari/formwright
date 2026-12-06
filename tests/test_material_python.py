"""The Python material API: build, validate, round-trip and render graphs,
and render every shipped example material."""
import struct
import sys
import tempfile
from pathlib import Path

import _andcc_material as mat


def floats(image):
    return struct.unpack("%df" % (len(image.pixels) // 4), image.pixels)


def build_and_render():
    g = mat.Graph("Test", size=32)
    noise = g.node("perlin_noise", scale=4, seed=1)
    mask = g.node("histogram_scan", input=noise, position=1.0)
    red = g.node("uniform", color=[1, 0, 0])
    blue = g.node("uniform", color=(0, 0, 1))
    g.output("base_color", g.node("blend", foreground=red, background=blue,
                                  mask=mask))
    g.output("height", noise)
    images = g.render()
    base = images["base_color"]
    assert (base.width, base.height, base.channels) == (32, 32, 4)
    assert base.texel(3, 3) == [1.0, 0.0, 0.0, 1.0], base.texel(3, 3)
    assert images["height"].channels == 1
    assert g.render(size=8)["height"].width == 8

    again = mat.Graph.from_json(g.to_json())
    assert again.hash() == g.hash()
    assert floats(again.render()["height"]) == floats(images["height"])
    assert again.outputs == g.outputs
    assert [n["type"] for n in again.nodes][:2] == ["perlin_noise",
                                                    "histogram_scan"]


def rejects_bad_nodes():
    g = mat.Graph()
    for call in (
        lambda: g.node("no_such_node"),
        lambda: g.node("perlin_noise", bogus=1),
        lambda: g.node("cells", mode="f9"),
        lambda: g.node("invert", input="missing"),
        lambda: g.output("x", "missing"),
    ):
        try:
            call()
        except ValueError:
            continue
        raise AssertionError("accepted a bad node")
    # A failed node leaves the graph as it was.
    assert g.nodes == []


def inputs_drive_input_nodes():
    g = mat.Graph(size=16)
    g.output("out", g.node("input", name="curvature", default=0.25))
    assert floats(g.render()["out"])[0] == 0.25
    given = {"curvature": mat.Image.constant(4, 4, 0.75)}
    assert floats(g.render(inputs=given)["out"])[0] == 0.75
    preview = mat.preview_inputs(16)
    for name in ("height", "curvature", "ambient_occlusion"):
        assert name in preview, name


def catalog_is_complete():
    kinds = {entry["type"]: entry for entry in mat.catalog()}
    for name in ("perlin_noise", "cells", "tile", "blend", "histogram_scan",
                 "normal_from_height", "gradient_map", "warp"):
        assert name in kinds, name
    assert "choices" in kinds["blend"]["params"]["mode"]
    assert kinds["blend"]["inputs"] == ["foreground", "background", "mask"]


def examples_render(directory):
    paths = sorted(Path(directory).glob("*.json"))
    assert paths, "no example materials in " + directory
    with tempfile.TemporaryDirectory() as out:
        for path in paths:
            g = mat.Graph.load(path)
            for name in ("base_color", "roughness", "normal"):
                assert name in g.outputs, (path.name, name)
            written = g.save_pngs(Path(out) / path.stem, size=32,
                                  inputs=mat.preview_inputs(32))
            assert len(written) == len(g.outputs)
            for image in g.render(size=16).values():
                assert all(v == v for v in floats(image)), path.name


def main():
    build_and_render()
    rejects_bad_nodes()
    inputs_drive_input_nodes()
    catalog_is_complete()
    examples_render(sys.argv[1])
    print("python material graph tests passed")


if __name__ == "__main__":
    main()
