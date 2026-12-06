#include "dcc/material_graph.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

template <typename Fn> void require_throws(Fn &&fn, const std::string &what) {
    try {
        fn();
    } catch (const std::invalid_argument &) {
        return;
    }
    require(false, "expected a rejection: " + what);
}

bool near(float a, float b, float eps = 1e-4F) {
    return std::abs(a - b) < eps;
}

void graph_image_upload_preserves_precision() {
    dcc::GraphImage height(2, 1, 1);
    height.pixels = {0.5F, 12345.F / 65535.F};
    const auto gray = dcc::graph_image_rgba16(height);
    require(gray.size() == 8 && gray[0] == 32768 && gray[1] == 32768 &&
                gray[3] == 65535 && gray[4] == 12345,
            "16-bit gray upload lost precision or alpha");
    dcc::GraphImage normal(1, 1, 4);
    normal.pixels = {0.50002F, 0.25F, 1.5F, -0.5F};
    const auto rgba = dcc::graph_image_rgba16(normal);
    require(rgba[0] == 32769 && rgba[1] == 16384 && rgba[2] == 65535 &&
                rgba[3] == 0,
            "16-bit RGBA upload lost precision or clamping");
    normal.pixels[0] = std::numeric_limits<float>::quiet_NaN();
    require_throws([&] { (void)dcc::graph_image_rgba16(normal); },
                   "non-finite graph texel");
}

// Every node, default parameters, every input fed by a noise: nothing throws
// and nothing is non-finite.
void every_node_renders() {
    for (const auto &spec : dcc::material_node_catalog()) {
        dcc::MaterialGraph graph;
        const auto noise = graph.add("perlin_noise", {});
        std::map<std::string, std::string> inputs;
        for (const auto &port : spec.inputs)
            inputs[port] = noise;
        const auto node = graph.add(spec.type, {}, inputs);
        graph.output("out", node);
        const auto images = dcc::render_material_graph(graph, 32);
        const auto &img = images.at("out");
        require(img.width == 32 && img.height == 32,
                spec.type + ": wrong size");
        require(img.pixels.size() == 32U * 32U * img.channels,
                spec.type + ": wrong pixel count");
        for (const float v : img.pixels)
            require(std::isfinite(v), spec.type + ": non-finite value");
    }
}

// Opposite borders of a tileable generator differ no more than neighbours
// inside the image do.
void generators_tile() {
    for (const char *type : {"perlin_noise", "cells", "tile", "white_noise"}) {
        dcc::MaterialGraph graph;
        graph.output("out", graph.add(type, {}));
        const auto img = dcc::render_material_graph(graph, 128).at("out");
        float interior = 0.F, border = 0.F;
        for (std::int64_t y = 0; y < 128; ++y) {
            for (std::int64_t x = 1; x < 128; ++x)
                interior = std::max(
                    interior, std::abs(img.at(x, y, 0) - img.at(x - 1, y, 0)));
            border = std::max(border,
                              std::abs(img.at(0, y, 0) - img.at(127, y, 0)));
        }
        require(border <= interior + 1e-5F,
                std::string(type) + " has a seam at the wrap");
    }
}

// The same graph at two sizes is the same picture.
void resolution_independent() {
    dcc::MaterialGraph graph;
    const auto noise = graph.add("perlin_noise", {{"octaves", 3.F}});
    graph.output("out",
                 graph.add("blur", {{"radius", 0.02F}}, {{"input", noise}}));
    const auto small = dcc::render_material_graph(graph, 64).at("out");
    const auto large = dcc::render_material_graph(graph, 256).at("out");
    float total = 0.F;
    for (std::int64_t y = 0; y < 64; ++y)
        for (std::int64_t x = 0; x < 64; ++x)
            total +=
                std::abs(small.at(x, y, 0) -
                         large.sample((static_cast<float>(x) + 0.5F) / 64,
                                      (static_cast<float>(y) + 0.5F) / 64, 0));
    require(total / (64.F * 64.F) < 0.03F,
            "64 and 256 renders disagree: " +
                std::to_string(total / (64.F * 64.F)));
}

dcc::MaterialGraph rust() {
    dcc::MaterialGraph g;
    g.name = "Rusty steel";
    const auto clouds = g.add("perlin_noise", {{"scale", 3.F}, {"seed", 4.F}});
    const auto grain = g.add("perlin_noise", {{"scale", 32.F}});
    const auto curvature = g.add(
        "input", {{"name", std::string("curvature")}, {"default", 0.5F}});
    const auto mix =
        g.add("blend", {{"mode", std::string("overlay")}},
              {{"foreground", curvature}, {"background", clouds}});
    const auto warped = g.add("warp", {{"intensity", 2.F}},
                              {{"input", mix}, {"gradient", grain}});
    const auto mask =
        g.add("histogram_scan", {{"position", 0.4F}, {"contrast", 0.7F}},
              {{"input", warped}});
    const auto steel =
        g.add("uniform", {{"color", std::vector<float>{0.56F, 0.57F, 0.58F}}});
    const auto rust_color =
        g.add("gradient_map",
              {{"stops", std::vector<float>{0.F, 0.2F, 0.07F, 0.02F, 1.F,
                                            0.55F, 0.25F, 0.08F}}},
              {{"input", grain}});
    const auto base = g.add(
        "blend", {},
        {{"foreground", rust_color}, {"background", steel}, {"mask", mask}});
    g.output("base_color", base);
    g.output("metallic", g.add("invert", {}, {{"input", mask}}));
    g.output("roughness",
             g.add("levels", {{"out_low", 0.3F}}, {{"input", mask}}));
    g.output("normal", g.add("normal_from_height", {}, {{"input", grain}}));
    return g;
}

void json_round_trip() {
    const auto graph = rust();
    const auto text = dcc::material_graph_to_json(graph);
    const auto back = dcc::material_graph_from_json(text);
    require(dcc::material_graph_to_json(back) == text,
            "JSON does not round-trip");
    require(dcc::material_graph_hash(back) == dcc::material_graph_hash(graph),
            "hash differs after a round trip");
    require(back.name == "Rusty steel", "name lost");
    const auto a = dcc::render_material_graph(graph, 32);
    const auto b = dcc::render_material_graph(back, 32);
    require(a.at("base_color").pixels == b.at("base_color").pixels,
            "round-tripped graph renders differently");
    // Escapes and whitespace a hand-written file may carry.
    const auto hand = dcc::material_graph_from_json(
        R"({ "format": "formwright.material/1", "name": "A \"q\" é",
             "nodes": [ {"id": "n", "type": "checker",
                         "params": {"tiles": 2}} ],
             "outputs": {"height": "n"} })");
    require(hand.name == "A \"q\" \xC3\xA9", "escape decoding");
    require_throws([] { (void)dcc::material_graph_from_json("{"); },
                   "truncated JSON");
    require_throws(
        [] {
            (void)dcc::material_graph_from_json(
                R"({"format": "other", "nodes": []})");
        },
        "wrong format tag");
}

void deterministic_across_threads() {
    const auto graph = rust();
    dcc::set_sculpt_threads(1);
    const auto one = dcc::render_material_graph(graph, 64);
    dcc::set_sculpt_threads(8);
    const auto many = dcc::render_material_graph(graph, 64);
    for (const auto &[name, img] : one)
        require(img.pixels == many.at(name).pixels,
                name + " depends on the thread count");
}

void validation() {
    const auto broken = [](auto edit) {
        dcc::MaterialGraph g;
        const auto a = g.add("perlin_noise", {}, {}, "a");
        g.add("invert", {}, {{"input", a}}, "b");
        g.output("out", "b");
        edit(g);
        return g;
    };
    require_throws(
        [&] {
            dcc::validate_material_graph(
                broken([](auto &g) { g.nodes[0].type = "nope"; }));
        },
        "unknown type");
    require_throws(
        [&] {
            dcc::validate_material_graph(
                broken([](auto &g) { g.nodes[0].params["bogus"] = 1.F; }));
        },
        "unknown parameter");
    require_throws(
        [&] {
            dcc::validate_material_graph(broken([](auto &g) {
                g.nodes[0].params["scale"] = std::string("big");
            }));
        },
        "wrong parameter kind");
    require_throws(
        [&] {
            dcc::validate_material_graph(broken([](auto &g) {
                g.add("cells", {{"mode", std::string("f9")}});
            }));
        },
        "bad choice");
    require_throws(
        [&] {
            dcc::validate_material_graph(
                broken([](auto &g) { g.nodes[1].inputs["input"] = "zzz"; }));
        },
        "missing source");
    require_throws(
        [&] {
            dcc::validate_material_graph(broken([](auto &g) {
                g.nodes[0].type = "invert";
                g.nodes[0].inputs["input"] = "b";
            }));
        },
        "cycle");
    require_throws(
        [&] {
            dcc::validate_material_graph(
                broken([](auto &g) { g.outputs["x"] = "zzz"; }));
        },
        "dangling output");
    require_throws(
        [&] {
            dcc::validate_material_graph(
                broken([](auto &g) { g.add("uniform", {}, {}, "a"); }));
        },
        "duplicate id");
    require_throws(
        [&] {
            auto g = broken([](auto &) {});
            g.nodes[1].inputs.clear();
            (void)dcc::render_material_graph(g, 8);
        },
        "unconnected required input");
}

void semantics() {
    dcc::MaterialGraph g;
    const auto half = g.add("uniform", {{"color", std::vector<float>{0.5F}}});
    g.output("multiply", g.add("blend", {{"mode", std::string("multiply")}},
                               {{"foreground", half}, {"background", half}}));
    const auto noise = g.add("perlin_noise", {});
    g.output("none",
             g.add("histogram_scan", {{"position", 0.F}}, {{"input", noise}}));
    g.output("all",
             g.add("histogram_scan", {{"position", 1.F}}, {{"input", noise}}));
    g.output("flat", g.add("normal_from_height", {}, {{"input", half}}));
    g.output("fallback", g.add("input", {{"name", std::string("ao")},
                                         {"default", 0.25F}}));
    g.output("given", g.add("input", {{"name", std::string("curvature")}}));
    g.output("hue",
             g.add("hsl", {{"hue", 0.5F}},
                   {{"input",
                     g.add("uniform",
                           {{"color", std::vector<float>{1.F, 0.F, 0.F}}})}}));
    dcc::GraphInputs inputs;
    inputs["curvature"] = dcc::GraphImage(4, 4, 1, 0.75F);
    const auto out = dcc::render_material_graph(g, 16, inputs);
    require(near(out.at("multiply").pixels[0], 0.25F), "multiply blend");
    for (const float v : out.at("none").pixels)
        require(v == 0.F, "position 0 lets nothing through");
    for (const float v : out.at("all").pixels)
        require(v == 1.F, "position 1 lets everything through");
    const auto &flat = out.at("flat");
    require(near(flat.at(3, 3, 0), 0.5F) && near(flat.at(3, 3, 1), 0.5F) &&
                near(flat.at(3, 3, 2), 1.F),
            "flat height is a straight-up normal");
    require(near(out.at("fallback").pixels[5], 0.25F), "input default");
    require(near(out.at("given").pixels[5], 0.75F), "supplied input");
    const auto &hue = out.at("hue");
    require(near(hue.at(0, 0, 0), 0.F) && near(hue.at(0, 0, 1), 1.F) &&
                near(hue.at(0, 0, 2), 1.F),
            "half a turn takes red to cyan");
}

} // namespace

int main() {
    graph_image_upload_preserves_precision();
    every_node_renders();
    generators_tile();
    resolution_independent();
    json_round_trip();
    deterministic_across_threads();
    validation();
    semantics();
    std::cout << "material graph tests passed\n";
    return 0;
}
