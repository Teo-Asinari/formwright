#include "dcc/surface_graph.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>

namespace {

using dcc::PreviewScene;
using dcc::surface::apply_graph;
using dcc::surface::parse_graph;

void require(bool ok, const std::string &what) {
    if (!ok) {
        std::cerr << "FAILED: " << what << '\n';
        std::exit(1);
    }
}

bool near(float a, float b, float within = 0.01F) {
    return std::abs(a - b) <= within;
}

// One quad over the whole of UV space, with material 0.
PreviewScene quad() {
    PreviewScene s;
    s.vertices = {{{0.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 0.F},
                  {{1.F, 0.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 0.F},
                  {{1.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 1.F, 1.F},
                  {{0.F, 1.F, 0.F}, {0.F, 0.F, 1.F}, 0.F, 1.F}};
    s.indices = {0, 1, 2, 0, 2, 3};
    dcc::PreviewDraw d;
    d.index_count = 6;
    d.material = 0;
    s.draws.push_back(d);
    s.materials.push_back(dcc::material_from_draw(d, "Mat"));
    return s;
}

std::string graph(const std::string &nodes) {
    return R"({"nodes": {)" + nodes + "}}";
}

const char *const kOut =
    R"("Out": {"type": "material_output", "surface": "P"})";

void plain_values_make_no_map() {
    auto s = quad();
    std::set<std::int32_t> owned;
    const auto g = parse_graph(
        graph(R"("P": {"type": "principled_bsdf", "base_color": [1, 0, 0],
                 "roughness": 0.25, "metallic": 1, "coat": 0.5},)" +
              std::string(kOut)),
        ".");
    const auto changed = apply_graph(s, 0, g, 64, owned);
    require(changed.empty() && s.textures.empty(), "constants made a map");
    const auto &d = s.draws[0];
    require(near(d.roughness, 0.25F) && near(d.metallic, 1.F),
            "values did not reach the draw");
    require(near(d.base_color.x, 1.F) && near(d.base_color.y, 0.F),
            "base colour wrong");
    require(near(d.bsdf.coat, 0.5F), "coat did not reach the draw");
    require(d.textures[0] == -1, "a constant base colour bound a map");
}

void varying_input_bakes_and_reuses_its_map() {
    auto s = quad();
    std::set<std::int32_t> owned;
    const auto text = [](const char *scale) {
        return graph(
            std::string(R"("C": {"type": "checker_texture", "scale": )") +
            scale + R"(, "color1": [1, 1, 1], "color2": [0, 0, 0]},
              "P": {"type": "principled_bsdf", "base_color": "C:color",
                    "roughness": "C:fac"},)" +
            kOut);
    };
    apply_graph(s, 0, parse_graph(text("2"), "."), 32, owned);
    require(s.draws[0].textures[0] >= 0, "a checker did not bake a base map");
    require(s.draws[0].textures[1] >= 0, "a checker did not bake roughness");
    const auto &t =
        s.textures[static_cast<std::size_t>(s.draws[0].textures[0])];
    require(t.width == 32 && t.rgba.size() == 32U * 32U * 4U,
            "bake has the wrong size");
    bool black = false, white = false;
    for (std::size_t i = 0; i < t.rgba.size(); i += 4) {
        black = black || t.rgba[i] == 0;
        white = white || t.rgba[i] == 255;
    }
    require(black && white, "the checker has not two colours");
    const auto count = s.textures.size();
    apply_graph(s, 0, parse_graph(text("4"), "."), 32, owned);
    require(s.textures.size() == count, "a second bake added textures");
}

void generated_coordinates_follow_the_mesh() {
    auto s = quad();
    // Move the mesh away: Generated stays 0..1 across it.
    for (auto &v : s.vertices)
        v.position.x += 100.F;
    std::set<std::int32_t> owned;
    const auto g = parse_graph(graph(R"("T": {"type": "texture_coordinate"},
                 "X": {"type": "separate", "input": "T:generated"},
                 "P": {"type": "principled_bsdf", "roughness": "X:x"},)" +
                                     std::string(kOut)),
                               ".");
    apply_graph(s, 0, g, 16, owned);
    const auto slot = s.draws[0].textures[1];
    require(slot >= 0, "Generated did not vary");
    const auto &t = s.textures[static_cast<std::size_t>(slot)];
    require(t.rgba[0] < 30 && t.rgba[(16 * 8 - 1) * 4] > 220,
            "Generated did not run across the object");
}

void scene_map_binds_untouched() {
    auto s = quad();
    dcc::PreviewTexture map;
    map.width = map.height = 2;
    map.rgba.assign(16, 200);
    s.textures.push_back(map);
    s.draws[0].textures[0] = 0;
    s.materials[0].textures[0] = 0;
    std::set<std::int32_t> owned;
    const auto starter = dcc::surface::starter_graph(s.draws[0]);
    const auto changed =
        apply_graph(s, 0, parse_graph(starter, "."), 64, owned);
    require(changed.empty(), "a wired map was baked");
    require(s.textures.size() == 1 && s.draws[0].textures[0] == 0,
            "a wired map was not bound as it is");
    // And a map no longer wired in is never overwritten.
    const auto g = parse_graph(graph(R"("C": {"type": "checker_texture"},
                 "P": {"type": "principled_bsdf", "base_color": "C:color"},)" +
                                     std::string(kOut)),
                               ".");
    apply_graph(s, 0, g, 8, owned);
    require(s.textures.size() == 2 && s.textures[0].rgba[0] == 200,
            "a bake overwrote an imported map");
}

void shaders_mix_per_texel() {
    auto s = quad();
    std::set<std::int32_t> owned;
    const auto g =
        parse_graph(graph(R"("A": {"type": "diffuse_bsdf", "color": [1, 0, 0]},
                 "T": {"type": "transparent_bsdf"},
                 "E": {"type": "emission", "color": [0, 1, 0], "strength": 4},
                 "M": {"type": "mix_shader", "fac": 0.5, "a": "A", "b": "T"},
                 "P": {"type": "add_shader", "a": "M", "b": "E"},)" +
                          std::string(kOut)),
                    ".");
    apply_graph(s, 0, g, 8, owned);
    const auto &d = s.draws[0];
    require(near(d.bsdf.emission_strength, 4.F, 0.05F),
            "Add Shader lost the emission");
    require(near(d.bsdf.emission_color.y, 1.F), "emission colour wrong");
    require(d.bsdf.alpha_mode == dcc::AlphaMode::opaque ||
                d.bsdf.alpha_mode == dcc::AlphaMode::blend,
            "alpha mode out of range");
}

void mute_and_reroute_pass_through() {
    auto s = quad();
    std::set<std::int32_t> owned;
    const auto g = parse_graph(graph(R"("V": {"type": "value", "value": 0.75},
                 "R": {"type": "reroute", "input": "V"},
                 "I": {"type": "invert", "mute": true, "input": "R"},
                 "P": {"type": "principled_bsdf", "roughness": "I"},)" +
                                     std::string(kOut)),
                               ".");
    apply_graph(s, 0, g, 8, owned);
    require(near(s.draws[0].roughness, 0.75F),
            "a muted node and a reroute did not pass through");
}

// The Volume output: one Principled Volume keeps its own values, and with no
// Surface beside it the material has none; Add Shader sums Volume Scatter
// and Volume Absorption into values that scatter and absorb the same.
void volumes_bake_from_the_volume_output() {
    auto s = quad();
    std::set<std::int32_t> owned;
    auto g = parse_graph(
        graph(R"("V": {"type": "principled_volume", "color": [0.6, 0.5, 0.4],
                 "density": 2, "anisotropy": 0.3,
                 "absorption_color": [0.25, 0.25, 0.25],
                 "emission_strength": 0.5, "emission_color": [1, 0.5, 0]},
               "Out": {"type": "material_output", "volume": "V"})"),
        ".");
    (void)apply_graph(s, 0, g, 16, owned);
    const auto &v = s.draws[0].volume;
    require(!v.surface && near(v.density, 2.F) && near(v.color.x, 0.6F) &&
                near(v.color.z, 0.4F) && near(v.anisotropy, 0.3F) &&
                near(v.absorption_color.y, 0.25F) &&
                near(v.emission_strength, 0.5F) &&
                near(v.emission_color.y, 0.5F),
            "a lone Principled Volume keeps its values, and no surface");
    require(s.materials[0].volume == v, "the material holds the volume");

    g = parse_graph(graph(R"("P": {"type": "principled_bsdf"},
               "S": {"type": "volume_scatter", "color": [0.8, 0.8, 0.8],
                     "density": 1, "anisotropy": 0.5},
               "A": {"type": "volume_absorption", "color": [0.5, 0.5, 0.5],
                     "density": 2},
               "Add": {"type": "add_shader", "a": "S", "b": "A"},
               "Out": {"type": "material_output", "surface": "P",
                       "volume": "Add"})"),
                    ".");
    (void)apply_graph(s, 0, g, 16, owned);
    const auto &w = s.draws[0].volume;
    // As the tracers make coefficients of them (make_volume).
    const float scatter = w.color.x * w.density;
    const float extinction =
        (w.color.x +
         (1.F - w.color.x) * (1.F - std::sqrt(w.absorption_color.x))) *
        w.density;
    require(w.surface && near(scatter, 0.8F) && near(extinction, 1.8F) &&
                near(w.anisotropy, 0.5F),
            "Add Shader sums scattering and absorption");
}

void bad_graphs_are_refused() {
    const auto refused = [](const std::string &text) {
        try {
            static_cast<void>(parse_graph(text, "."));
        } catch (const std::invalid_argument &) {
            return true;
        }
        return false;
    };
    require(refused(graph(R"("X": {"type": "nope"})")), "unknown type taken");
    require(refused(graph(R"("P": {"type": "principled_bsdf"})")),
            "no output taken");
    require(refused(graph(R"("A": {"type": "invert", "input": "B"},
                             "B": {"type": "invert", "input": "A"},
                             "Out": {"type": "material_output"})")),
            "cycle taken");
    require(refused(graph(
                R"("P": {"type": "principled_bsdf", "roughness": "Z"},)" +
                std::string(kOut))),
            "missing link taken");
}

void every_type_has_a_description() {
    for (const auto &type : dcc::surface::node_types())
        require(!dcc::surface::node_doc(type).empty(), type + " has no doc");
}

} // namespace

int main() {
    plain_values_make_no_map();
    varying_input_bakes_and_reuses_its_map();
    generated_coordinates_follow_the_mesh();
    scene_map_binds_untouched();
    shaders_mix_per_texel();
    mute_and_reroute_pass_through();
    volumes_bake_from_the_volume_output();
    bad_graphs_are_refused();
    every_type_has_a_description();
    std::cout << "surface graph tests passed\n";
    return 0;
}
