// The world graph: graphs are checked as they are read, and each node
// lights the right part of the sky -- the sky blue overhead at noon and red
// at sunset, a gradient's ends where they belong, a skybox's faces in their
// directions, clouds only where there is cover, the output's strength and
// rotation. On failure each check prints what it measured.
#include "dcc/project.hpp"
#include "dcc/realtime_render.hpp"
#include "dcc/world_graph.hpp"
#include "scratch_path.hpp"
#include "world_node_cases.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::uint32_t kW = 128, kH = 64;
using Color = std::array<float, 3>;

void require(bool condition, const std::string &what, float measured = 0.F) {
    if (!condition) {
        std::cerr << "world graph test failed: " << what << " (measured "
                  << measured << ")\n";
        std::exit(1);
    }
}

std::string refusal(const std::string &json) {
    try {
        (void)dcc::world::parse_graph(json, ".");
    } catch (const std::invalid_argument &e) {
        return e.what();
    }
    return {};
}

std::vector<float> make(const std::string &nodes,
                        const std::filesystem::path &folder = ".") {
    return dcc::world::render(
        dcc::world::parse_graph(R"({"nodes": {)" + nodes + "}}", folder), kW,
        kH);
}

// The texel looking along a world direction (Y up).
std::array<float, 3> look(const std::vector<float> &img, dcc::Vec3 dir) {
    const auto p = dcc::world_to_probe(dir);
    float phi = std::atan2(p.y, p.x);
    if (phi < 0.F)
        phi += 6.2831853F;
    const float theta = std::acos(std::clamp(p.z, -1.F, 1.F));
    const auto x =
        std::min(static_cast<std::uint32_t>(phi / 6.2831853F * kW), kW - 1);
    const auto y =
        std::min(static_cast<std::uint32_t>(theta / 3.1415927F * kH), kH - 1);
    const auto at = (static_cast<std::size_t>(y) * kW + x) * 3;
    return {img[at], img[at + 1], img[at + 2]};
}

void graphs_are_checked() {
    require(refusal(R"({"nodes": {"s": {"type": "skyy"}}})")
                    .find("unknown or missing \"type\"") != std::string::npos,
            "an unknown type");
    require(refusal(R"({"nodes": {"s": {"type": "sky", "sun_elevaton": 3},
        "o": {"type": "output", "input": "s"}}})")
                    .find("unknown parameter \"sun_elevaton\"") !=
                std::string::npos,
            "a misspelt parameter");
    require(refusal(R"({"nodes": {"s": {"type": "sky"}}})")
                    .find("no node of type \"output\"") != std::string::npos,
            "no output");
    require(refusal(R"({"nodes": {"o": {"type": "output", "input": "x"}}})")
                    .find("names no node") != std::string::npos,
            "an input naming nothing");
    require(refusal(R"({"nodes": {"r": {"type": "color_ramp", "input": "r",
        "stops": [[0, [1,1,1]]]}, "o": {"type": "output", "input": "r"}}})")
                    .find("cycle") != std::string::npos,
            "a cycle");
}

void skies_light_as_they_should() {
    const auto noon = make(R"("s": {"type": "sky", "sun_elevation": 60},
        "o": {"type": "output", "input": "s"})");
    const auto up = look(noon, {0.F, 1.F, 0.F});
    require(up[2] > up[0] * 1.5F, "the noon sky is blue overhead",
            up[2] / up[0]);
    const auto sunset = make(R"("s": {"type": "sky", "sun_elevation": 1,
        "sun_azimuth": 90}, "o": {"type": "output", "input": "s"})");
    const auto glow = look(sunset, {1.F, 0.05F, 0.F});
    require(glow[0] > glow[2], "the sunset horizon is red toward the sun",
            glow[0] / glow[2]);
    const auto gradient = make(R"("g": {"type": "gradient",
        "zenith": [0, 0, 1], "horizon": [1, 1, 1], "ground": [1, 0, 0]},
        "o": {"type": "output", "input": "g"})");
    require(look(gradient, {0.F, 1.F, 0.F})[2] > 0.9F &&
                look(gradient, {0.F, -1.F, 0.F})[0] > 0.9F &&
                look(gradient, {0.F, -1.F, 0.F})[2] < 0.1F,
            "a gradient's zenith up and ground down");
}

void nodes_do_what_they_say() {
    // No cover, no change; full cover, clouds overhead.
    const std::string base = R"("g": {"type": "gradient"},)";
    const auto clear = make(base + R"("c": {"type": "clouds", "input": "g",
        "coverage": 0}, "o": {"type": "output", "input": "c"})");
    const auto bare = make(base + R"("o": {"type": "output", "input": "g"})");
    require(clear == bare, "clouds with no cover change nothing");
    const auto overcast = make(base + R"("c": {"type": "clouds", "input": "g",
        "coverage": 1, "softness": 0.01},
        "o": {"type": "output", "input": "c"})");
    const auto top = look(overcast, {0.F, 1.F, 0.F});
    require(std::abs(top[0] - top[2]) < 0.3F * top[0],
            "full cover is grey-white overhead, not sky blue",
            top[2] / top[0]);
    // Stars above the horizon only.
    const auto night = make(R"("s": {"type": "stars", "density": 0.5},
        "o": {"type": "output", "input": "s"})");
    float above = 0.F, below = 0.F;
    for (std::size_t i = 0; i < night.size(); ++i)
        (i < night.size() / 2 ? above : below) += night[i];
    require(above > 0.F && below < above * 0.05F, "stars above the horizon",
            below / std::max(above, 1e-6F));
    // Strength scales; a quarter turn moves the world a quarter round.
    const std::string noise = R"("n": {"type": "noise", "scale": 3},)";
    const auto plain =
        make(noise + R"("o": {"type": "output", "input": "n"})");
    const auto doubled = make(noise + R"("o": {"type": "output", "input": "n",
        "strength": 2})");
    require(std::abs(doubled[100] - 2.F * plain[100]) < 1e-5F, "strength",
            doubled[100] / plain[100]);
    const auto turned = make(noise + R"("o": {"type": "output", "input": "n",
        "rotation": 90})");
    const auto a = look(plain, {1.F, 0.2F, 0.F});
    const auto b = look(turned, {0.F, 0.2F, -1.F});
    const auto c = look(turned, {0.F, 0.2F, 1.F});
    require(std::abs(a[0] - b[0]) < 0.05F || std::abs(a[0] - c[0]) < 0.05F,
            "rotation turns the world about the vertical", a[0]);
    // A moon is bright where it is and nowhere near; haze tints the
    // horizon and not the zenith; lightning adds light somewhere.
    const auto moonlit = make(R"("m": {"type": "moon", "elevation": 30,
        "azimuth": 0, "size": 20, "glow": 0},
        "o": {"type": "output", "input": "m"})");
    const float on = look(moonlit, {0.F, 0.5F, -0.866F})[0];
    const float off = look(moonlit, {0.F, 0.5F, 0.866F})[0];
    require(on > 1.F && off == 0.F, "the moon where it is", on);
    const auto hazy = make(R"("g": {"type": "rgb", "color": [0, 0, 0]},
        "h": {"type": "haze", "input": "g", "color": [1, 0, 0], "amount": 1},
        "o": {"type": "output", "input": "h"})");
    require(look(hazy, {1.F, 0.01F, 0.F})[0] > 0.8F &&
                look(hazy, {0.F, 1.F, 0.F})[0] < 0.01F,
            "haze at the horizon, not overhead");
    const auto storm = make(R"("l": {"type": "lightning", "count": 3},
        "o": {"type": "output", "input": "l"})");
    float flash = 0.F;
    for (const float v : storm)
        flash = std::max(flash, v);
    require(flash > 1.F, "lightning lights the sky", flash);
    // Mix multiplies by a constant.
    const auto halved = make(noise + R"("m": {"type": "mix", "a": "n",
        "b": 0.5, "blend": "multiply"},
        "o": {"type": "output", "input": "m"})");
    require(std::abs(halved[300] - 0.5F * plain[300]) < 1e-5F, "multiply");
}

void skybox_faces_point_the_right_way() {
    const auto folder = dcc::test::scratch_path("formwright_skybox", "");
    std::filesystem::create_directories(folder);
    const std::array<std::array<std::uint8_t, 3>, 6> colors{{{255, 0, 0},
                                                             {0, 255, 0},
                                                             {0, 0, 255},
                                                             {255, 255, 0},
                                                             {255, 0, 255},
                                                             {0, 255, 255}}};
    const std::array<const char *, 6> names{"px", "nx", "py",
                                            "ny", "pz", "nz"};
    for (std::size_t f = 0; f < 6; ++f) {
        std::vector<std::uint8_t> rgba;
        for (int i = 0; i < 16; ++i)
            rgba.insert(rgba.end(),
                        {colors[f][0], colors[f][1], colors[f][2], 255});
        const auto png = dcc::encode_png_rgba8(4, 4, rgba);
        std::ofstream(folder / (std::string(names[f]) + ".png"),
                      std::ios::binary)
            .write(reinterpret_cast<const char *>(png.data()),
                   static_cast<std::streamsize>(png.size()));
    }
    const auto box = make(R"("b": {"type": "skybox", "faces": {"px": "px.png",
        "nx": "nx.png", "py": "py.png", "ny": "ny.png", "pz": "pz.png",
        "nz": "nz.png"}}, "o": {"type": "output", "input": "b"})",
                          folder);
    const std::array<dcc::Vec3, 6> dirs{
        {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
    for (std::size_t f = 0; f < 6; ++f) {
        const auto seen = look(box, dirs[f]);
        for (std::size_t k = 0; k < 3; ++k)
            require(std::abs(seen[k] -
                             static_cast<float>(colors[f][k]) / 255.F) < 0.01F,
                    std::string("skybox face ") + names[f] +
                        " seen along its axis",
                    seen[k]);
    }
    std::filesystem::remove_all(folder);
}

// The graph as GLSL: one statement a node, a permutation row a noise
// seed, and lightning read from its own baked panorama -- the bolts alone,
// the input left black.
void shaders_are_written() {
    const auto graph = dcc::world::parse_graph(R"({"nodes": {
        "air": {"type": "gradient"},
        "far": {"type": "noise", "seed": 4},
        "veil": {"type": "cloud_volume", "input": "air", "seed": 9},
        "bolts": {"type": "lightning", "input": "veil", "count": 1},
        "mixed": {"type": "mix", "a": "bolts", "b": [0.1, 0.2, 0.3],
                  "fac": "far", "blend": "screen"},
        "out": {"type": "output", "input": "mixed"}}})",
                                               ".");
    const auto made = dcc::world::shader(graph);
    require(made.source.find("vec3 world_radiance(") != std::string::npos,
            "the shader defines world_radiance");
    require(made.perm_rows == 2, "one permutation row a seed",
            static_cast<float>(made.perm_rows));
    require(made.perm.size() == 512, "256 entries a row",
            static_cast<float>(made.perm.size()));
    require(made.baked.size() == 1, "lightning is baked",
            static_cast<float>(made.baked.size()));
    const auto bolts = dcc::world::bake(graph, made.baked.front(), kW, kH);
    float darkest = 1e9F;
    for (const float v : bolts)
        darkest = std::min(darkest, v);
    require(darkest == 0.F, "a baked node leaves its input black", darkest);
}

// Sockets, as Blender types them: a link names an output ("noise:color")
// or reads the first; one into a Value converts -- a colour to its
// luminance -- and the shader writes only the outputs links read.
void sockets_convert() {
    const auto unknown = refusal(R"({"nodes": {"n": {"type": "noise"},
        "o": {"type": "output", "input": "n:colour"}}})");
    require(unknown.find("has no output \"colour\" (fac, color)") !=
                std::string::npos,
            "an unknown output is refused, naming those there are");
    const auto grey = make(R"("r": {"type": "rgb", "color": [1, 0, 0]},
        "ramp": {"type": "color_ramp", "input": "r",
                 "stops": [[0, [0, 0, 0]], [1, [1, 1, 1]]]},
        "o": {"type": "output", "input": "ramp"})");
    require(std::abs(grey[0] - 0.2126F) < 1e-3F,
            "red into a Value is its luminance", grey[0]);
    const auto fac = make(R"("n": {"type": "noise"},
        "o": {"type": "output", "input": "n"})");
    const auto color = make(R"("n": {"type": "noise"},
        "o": {"type": "output", "input": "n:color"})");
    float tinted = 0.F;
    for (std::size_t i = 0; i < color.size(); i += 3) {
        require(color[i] == fac[i], "a noise's red is its Fac", color[i]);
        tinted = std::max(tinted, std::abs(color[i + 1] - color[i]));
    }
    require(tinted > 0.05F, "a noise's green is another noise", tinted);
    const auto cells = make(R"("v": {"type": "voronoi", "scale": 3},
        "o": {"type": "output", "input": "v:color"})");
    float spread = 0.F;
    for (std::size_t i = 3; i < cells.size(); i += 3)
        spread = std::max(spread, std::abs(cells[i] - cells[0]));
    require(spread > 0.2F, "each Voronoi cell has its own colour", spread);
    const auto graph = dcc::world::parse_graph(R"({"nodes": {
        "n": {"type": "noise"},
        "s": {"type": "separate", "input": "n:color", "channel": "y"},
        "m": {"type": "mix", "a": "s", "b": "s:z", "fac": "n:color"},
        "o": {"type": "output", "input": "m"}}})",
                                               ".");
    const auto source = dcc::world::shader(graph).source;
    const auto count = [&](const std::string &what) {
        std::size_t found = 0;
        for (auto at = source.find(what); at != std::string::npos;
             at = source.find(what, at + 1))
            ++found;
        return found;
    };
    // Nodes in order: n0 noise, n1 separate, n2 mix, n3 output. The
    // noise's Color and the separate's Y (its channel) and Z are read.
    require(count("vec3 n0_1 =") == 1 && count("vec3 n1_1 =") == 1 &&
                count("vec3 n1_2 =") == 1,
            "the outputs read are written once");
    require(count("vec3 n2_1 =") == 0, "an output no link reads is not");
    require(count("w_lum(") > 1, "a colour into a Value is converted");
}

// Blender's other shader nodes: each is read and written into the shader,
// their words are checked, and Map Range steps on the CPU as on the GPU.
void blender_nodes_are_written() {
    const auto graph = dcc::world::parse_graph(R"({"nodes": {
        "g": {"type": "gradient_texture", "gradient_type": "radial"},
        "w": {"type": "wave", "wave_type": "rings", "direction": "spherical",
              "profile": "saw", "distortion": 1},
        "r": {"type": "vector_rotate", "rotation_type": "y", "angle": 30},
        "mg": {"type": "magic", "vector": "r"},
        "c": {"type": "checker", "vector": "r"},
        "b": {"type": "brick", "vector": "r"},
        "wn": {"type": "white_noise"},
        "i": {"type": "invert", "input": "c"},
        "ga": {"type": "gamma", "input": "i", "gamma": 2.2},
        "bc": {"type": "bright_contrast", "input": "ga", "contrast": 0.3},
        "bw": {"type": "rgb_to_bw", "input": "bc"},
        "bb": {"type": "blackbody", "temperature": 3000},
        "wl": {"type": "wavelength"},
        "m1": {"type": "mix", "a": "bb", "b": "wl", "fac": "bw"},
        "m2": {"type": "mix", "a": "m1", "b": "mg", "fac": "g:fac"},
        "m3": {"type": "mix", "a": "m2", "b": "b", "fac": "wn:value"},
        "m4": {"type": "mix", "a": "m3", "b": "wn:color", "fac": "b:fac"},
        "m5": {"type": "mix", "a": "m4", "b": "w", "fac": "w:fac"},
        "o": {"type": "output", "input": "m5"}}})",
                                               ".");
    const auto source = dcc::world::shader(graph).source;
    for (const char *fn :
         {"w_gradient_tex(", "w_wave(", "w_magic(", "w_checker(", "w_brick(",
          "w_white(", "w_invert(", "w_gamma(", "w_bright_contrast(",
          "w_blackbody(", "w_wavelength(", "w_vector_rotate("}) {
        const auto first = source.find(fn);
        require(first != std::string::npos &&
                    source.find(fn, first + 1) != std::string::npos,
                std::string(fn) + " is defined and called");
    }
    require(refusal(R"({"nodes": {"g": {"type": "gradient_texture",
        "gradient_type": "conic"}, "o": {"type": "output", "input": "g"}}})")
                    .find("unknown gradient_type") != std::string::npos,
            "an unknown gradient type is refused");
    const auto steps = make(R"("e": {"type": "elevation"},
        "m": {"type": "map_range", "input": "e", "interpolation": "stepped",
              "steps": 2},
        "o": {"type": "output", "input": "m"})");
    for (const float v : steps)
        require(std::abs(v) < 1e-5F || std::abs(v - 0.5F) < 1e-5F ||
                    std::abs(v - 1.F) < 1e-5F,
                "stepped Map Range gives only its steps", v);
}

// Groups: an instance's nodes take its inputs -- a constant, a link or the
// group's default -- and a link to "instance:output" reads what the group
// gives it; a group may use another, but not itself.
void groups_flatten() {
    const std::string groups = R"("groups": {
        "tint": {
          "inputs": [{"name": "color", "socket": "color",
                      "default": [1, 0, 0]},
                     {"name": "amount", "socket": "value", "default": 1}],
          "outputs": [{"name": "result", "socket": "color"}],
          "nodes": {
            "in": {"type": "group_input"},
            "m": {"type": "mix", "a": [0, 0, 0], "b": "in:color",
                  "fac": "in:amount"},
            "out": {"type": "group_output", "result": "m"}}},
        "twice": {
          "inputs": [{"name": "color", "socket": "color"}],
          "outputs": [{"name": "result", "socket": "color"}],
          "nodes": {
            "in": {"type": "group_input"},
            "t": {"type": "group", "group": "tint", "color": "in",
                  "amount": 0.5},
            "out": {"type": "group_output", "result": "t:result"}}},
        "loop": {
          "outputs": [{"name": "r", "socket": "color"}],
          "nodes": {"l": {"type": "group", "group": "loop"},
                    "out": {"type": "group_output", "r": "l"}}}},)";
    const auto render = [&](const std::string &nodes) {
        return dcc::world::render(
            dcc::world::parse_graph(
                "{" + groups + R"("nodes": {)" + nodes + "}}", "."),
            kW, kH);
    };
    const auto near = [](const std::vector<float> &img, Color want) {
        return std::abs(img[0] - want[0]) < 1e-4F &&
               std::abs(img[1] - want[1]) < 1e-4F &&
               std::abs(img[2] - want[2]) < 1e-4F;
    };
    require(near(render(R"("g": {"type": "group", "group": "tint"},
        "o": {"type": "output", "input": "g"})"),
                 {1.F, 0.F, 0.F}),
            "an input left out is the group's default");
    require(near(render(R"("g": {"type": "group", "group": "tint",
        "color": [0, 1, 0], "amount": 0.25},
        "o": {"type": "output", "input": "g"})"),
                 {0.F, 0.25F, 0.F}),
            "an input given a constant reads it");
    require(near(render(R"("c": {"type": "rgb", "color": [0, 0, 1]},
        "g": {"type": "group", "group": "tint", "color": "c"},
        "o": {"type": "output", "input": "g:result"})"),
                 {0.F, 0.F, 1.F}),
            "an input given a link reads it, and an output is named");
    require(near(render(R"("w": {"type": "group", "group": "twice",
        "color": [1, 1, 1]}, "o": {"type": "output", "input": "w:result"})"),
                 {0.5F, 0.5F, 0.5F}),
            "a group uses another");
    const auto refused = [&](const std::string &nodes) {
        try {
            (void)dcc::world::parse_graph(
                "{" + groups + R"("nodes": {)" + nodes + "}}", ".");
        } catch (const std::invalid_argument &e) {
            return std::string(e.what());
        }
        return std::string();
    };
    require(refused(R"("l": {"type": "group", "group": "loop"},
        "o": {"type": "output", "input": "l"})")
                    .find("use itself") != std::string::npos,
            "a group that uses itself is refused");
    require(refused(R"("g": {"type": "group", "group": "tint", "hue": 1},
        "o": {"type": "output", "input": "g"})")
                    .find("has no input \"hue\"") != std::string::npos,
            "an input the group lacks is refused");
}

// Shaders, as Blender's world has them: a Background is its colour times
// its strength, shaders add and mix, a colour into the Surface is light of
// that colour, and a shader into anything but a Shader input is ignored.
void shaders_light() {
    const auto first = [](const std::vector<float> &img) {
        return Color{img[0], img[1], img[2]};
    };
    const auto near = [](Color a, Color b) {
        return std::abs(a[0] - b[0]) < 1e-4F &&
               std::abs(a[1] - b[1]) < 1e-4F && std::abs(a[2] - b[2]) < 1e-4F;
    };
    require(near(first(make(R"("bg": {"type": "background",
        "color": [1, 0.5, 0], "strength": 2},
        "o": {"type": "output", "input": "bg"})")),
                 {2.F, 1.F, 0.F}),
            "a background is its colour times its strength");
    require(near(first(make(R"("r": {"type": "background", "color": [1, 0, 0]},
        "g": {"type": "emission", "color": [0, 1, 0], "strength": 3},
        "m": {"type": "mix_shader", "fac": 0.25, "a": "r", "b": "g"},
        "add": {"type": "add_shader", "a": "m", "b": "r"},
        "o": {"type": "output", "input": "add"})")),
                 {1.75F, 0.75F, 0.F}),
            "shaders mix and add");
    require(
        near(first(make(R"("bg": {"type": "background", "color": [1, 0, 0]},
        "ramp": {"type": "color_ramp", "input": "bg",
                 "stops": [[0, [0, 1, 0]], [1, [1, 1, 1]]]},
        "o": {"type": "output", "input": "ramp"})")),
             {0.F, 1.F, 0.F}),
        "a shader into a colour ramp is no link");
}

// Curves, as Blender's curve widget makes them: through every point, two
// points a straight line, flat past the ends; RGB Curves' combined curve
// first and then each channel's, Float Curve on a value, both blended by
// Factor -- on the CPU, and written into the shader with their points in
// the parameters.
void curves_map() {
    using dcc::world::curve_at;
    const dcc::world::CurvePoints line{{0.F, 0.F}, {1.F, 1.F}};
    for (const float x : {0.1F, 0.37F, 0.8F})
        require(std::abs(curve_at(line, x) - x) < 1e-5F,
                "two points are a straight line", curve_at(line, x));
    const dcc::world::CurvePoints s{
        {0.F, 0.F}, {0.25F, 0.1F}, {0.75F, 0.9F}, {1.F, 1.F}};
    for (const auto &p : s)
        require(std::abs(curve_at(s, p[0]) - p[1]) < 1e-5F,
                "a curve passes through its points", curve_at(s, p[0]));
    float last = -1.F;
    for (int i = 0; i <= 100; ++i) {
        const float y = curve_at(s, static_cast<float>(i) / 100.F);
        require(y >= last - 1e-5F, "rising points rise between", y);
        last = y;
    }
    require(curve_at(s, 0.5F) > 0.45F && curve_at(s, 0.5F) < 0.55F,
            "an S curve is halfway at its middle", curve_at(s, 0.5F));
    const dcc::world::CurvePoints inner{{0.2F, 0.3F}, {0.8F, 0.6F}};
    require(curve_at(inner, 0.F) == 0.3F && curve_at(inner, 1.F) == 0.6F,
            "a curve is flat past its ends");
    // A dip before a steep last rise: Blender's end handle stands upright
    // there, and the curve must still stay near its points, not shoot off.
    const dcc::world::CurvePoints dip{
        {0.F, 0.F}, {0.5F, 0.7F}, {0.81F, 0.2F}, {1.F, 1.F}};
    for (int i = 0; i <= 200; ++i) {
        const float y = curve_at(dip, static_cast<float>(i) / 200.F);
        require(y > -0.25F && y < 1.25F, "a curve stays near its points", y);
    }

    const auto first = [](const std::vector<float> &img) {
        return Color{img[0], img[1], img[2]};
    };
    const auto near = [](Color a, Color b) {
        return std::abs(a[0] - b[0]) < 1e-4F &&
               std::abs(a[1] - b[1]) < 1e-4F && std::abs(a[2] - b[2]) < 1e-4F;
    };
    require(near(first(make(R"("k": {"type": "rgb_curves",
        "input": [0.2, 0.5, 0.8]}, "o": {"type": "output", "input": "k"})")),
                 {0.2F, 0.5F, 0.8F}),
            "RGB Curves left as they are change nothing");
    require(near(first(make(R"("k": {"type": "rgb_curves",
        "input": [0.2, 0.5, 0.8],
        "curves": {"c": [[0, 1], [1, 0]], "r": [[0, 0], [1, 0.5]]}},
        "o": {"type": "output", "input": "k"})")),
                 {0.4F, 0.5F, 0.2F}),
            "the combined curve, then the channel's");
    require(near(first(make(R"("k": {"type": "rgb_curves", "fac": 0.5,
        "input": [1, 1, 1], "curves": {"c": [[0, 0], [1, 0]]}},
        "o": {"type": "output", "input": "k"})")),
                 {0.5F, 0.5F, 0.5F}),
            "Factor blends from the input");
    require(near(first(make(R"("f": {"type": "float_curve", "input": 0.25,
        "curve": [[0, 1], [1, 0]]}, "o": {"type": "output", "input": "f"})")),
                 {0.75F, 0.75F, 0.75F}),
            "a Float Curve maps its value");
    require(near(first(make(R"("r": {"type": "rgb", "color": [1, 0, 0]},
        "f": {"type": "float_curve", "input": "r"},
        "o": {"type": "output", "input": "f"})")),
                 {0.2126F, 0.2126F, 0.2126F}),
            "a colour into a Float Curve is its luminance");
    require(refusal(R"({"nodes": {"f": {"type": "float_curve",
        "curve": [[0, 1]]}, "o": {"type": "output", "input": "f"}}})")
                    .find("two points or more") != std::string::npos,
            "a curve of one point is refused");
    require(refusal(R"({"nodes": {"k": {"type": "rgb_curves",
        "curves": {"a": [[0, 0], [1, 1]]}},
        "o": {"type": "output", "input": "k"}}})")
                    .find("no channel \"a\"") != std::string::npos,
            "an unknown channel is refused");
    const auto graph = dcc::world::parse_graph(R"({"nodes": {
        "e": {"type": "elevation"},
        "f": {"type": "float_curve", "input": "e",
              "curve": [[0, 0], [0.5, 0.8], [1, 1]]},
        "k": {"type": "rgb_curves", "input": "f"},
        "o": {"type": "output", "input": "k"}}})",
                                               ".");
    const auto made = dcc::world::shader(graph);
    require(made.source.find("w_rgb_curves(") != std::string::npos &&
                made.source.find("w_curve(") != std::string::npos,
            "the curves are written into the shader");
    // Three points of the float curve and two of each RGB curve, six
    // values a point, beside the nodes' other parameters.
    require(made.values.size() >= 3 * 6 + 4 * 2 * 6,
            "a curve's points are parameters",
            static_cast<float>(made.values.size()));
}

// Light Path's Is Camera Ray: 1 for the world seen behind the scene, 0 for
// the light it casts, so a mix by it shows one sky and lights by another;
// the shader takes which as an argument.
void camera_rays_differ() {
    const auto graph = dcc::world::parse_graph(R"({"nodes": {
        "seen": {"type": "rgb", "color": [0, 0, 1]},
        "lit": {"type": "rgb", "color": [1, 0.5, 0]},
        "path": {"type": "light_path"},
        "m": {"type": "mix", "a": "lit", "b": "seen", "fac": "path"},
        "o": {"type": "output", "input": "m"}}})",
                                               ".");
    require(dcc::world::reads_camera_ray(graph),
            "a graph with a Light Path reads camera rays");
    const auto light = dcc::world::render(graph, kW, kH);
    const auto shown = dcc::world::render(graph, kW, kH, true);
    require(light[0] == 1.F && light[2] == 0.F,
            "the light cast is the non-camera sky", light[0]);
    require(shown[0] == 0.F && shown[2] == 1.F,
            "camera rays see the camera sky", shown[2]);
    const auto source = dcc::world::shader(graph).source;
    require(source.find("float camera)") != std::string::npos &&
                source.find("vec3(camera)") != std::string::npos,
            "the shader is told which it draws, and the node reads it");
    require(!dcc::world::reads_camera_ray(dcc::world::parse_graph(
                R"({"nodes": {"g": {"type": "gradient"},
                "o": {"type": "output", "input": "g"}}})",
                ".")),
            "a graph without one does not");
}

// Muted nodes and reroutes, as Blender evaluates them: what read one reads
// its first linked input, through any chain of them; one reading nothing
// leaves its reader unlinked. An unlinked output is black.
void bypassed_nodes_pass_through() {
    const auto first = [](const std::vector<float> &img) {
        return Color{img[0], img[1], img[2]};
    };
    const auto near = [](Color a, Color b) {
        return std::abs(a[0] - b[0]) < 1e-4F &&
               std::abs(a[1] - b[1]) < 1e-4F && std::abs(a[2] - b[2]) < 1e-4F;
    };
    require(near(first(make(R"("r": {"type": "rgb", "color": [0.2, 0.4, 0.6]},
        "i": {"type": "invert", "input": "r", "mute": true},
        "o": {"type": "output", "input": "i"})")),
                 {0.2F, 0.4F, 0.6F}),
            "a muted node passes its first input through");
    require(near(first(make(R"("r": {"type": "rgb", "color": [0.2, 0.4, 0.6]},
        "a": {"type": "reroute", "input": "r"},
        "b": {"type": "reroute", "input": "a"},
        "m": {"type": "mix", "a": "b", "b": [1, 1, 1], "fac": 0.5,
              "hide": true},
        "o": {"type": "output", "input": "m"})")),
                 {0.6F, 0.7F, 0.8F}),
            "links pass through a chain of reroutes; a hidden node is drawn "
            "small, nothing more");
    require(near(first(make(R"("r": {"type": "rgb", "color": [1, 1, 1],
        "mute": true}, "o": {"type": "output", "input": "r"})")),
                 {0.F, 0.F, 0.F}),
            "a muted node with no input leaves its reader unlinked");
    require(near(first(make(R"("o": {"type": "output"})")), {0.F, 0.F, 0.F}),
            "an unlinked output is black");
    // In a group, and a muted group node passing its first linked input.
    const auto grouped = dcc::world::render(dcc::world::parse_graph(R"({
        "groups": {"g": {"inputs": [{"name": "c", "socket": "color"}],
                         "outputs": [{"name": "out", "socket": "color"}],
                         "nodes": {
          "group_input": {"type": "group_input"},
          "i": {"type": "invert", "input": "group_input:c", "mute": true},
          "group_output": {"type": "group_output", "out": "i"}}}},
        "nodes": {
          "r": {"type": "rgb", "color": [0.1, 0.2, 0.3]},
          "inst": {"type": "group", "group": "g", "c": "r"},
          "muted": {"type": "group", "group": "g", "c": "inst:out",
                    "mute": true},
          "o": {"type": "output", "input": "muted"}}})",
                                                                    "."),
                                            kW, kH);
    require(near(first(grouped), {0.1F, 0.2F, 0.3F}),
            "mutes work inside groups and on group nodes");
}

// Every node type, and every parameter of each, says what it is for: the
// World editor's tooltips show it, and a new one without it would show
// nothing.
void nodes_are_described() {
    for (const auto &type : dcc::world::node_types()) {
        require(!dcc::world::node_doc(type).empty(),
                type + " has a description");
        for (const auto &p : dcc::world::node_params(type))
            require(!p.doc.empty(),
                    type + "." + p.name + " has a description");
    }
    require(dcc::world::node_doc("skyy").empty(),
            "an unknown type has no description");
}

} // namespace

void cpu_primitives_are_evaluated() {
    const auto value = make(R"("v":{"type":"value","value":2},
      "o":{"type":"output","input":"v"})");
    require(std::abs(value[0] - 2.F) < 1e-6F,
            "CPU Value must not render black");
    const auto math = make(R"("m":{"type":"math","op":"multiply",
      "a":[0.2,0.3,0.4],"b":2},"o":{"type":"output","input":"m"})");
    require(std::abs(math[0] - 0.4F) < 1e-6F &&
                std::abs(math[2] - 0.8F) < 1e-6F,
            "CPU arithmetic retains independent channels");
    const auto channels =
        make(R"("c":{"type":"combine","r":0.2,"g":0.7,"b":0.4},
      "s":{"type":"separate","input":"c"},
      "o":{"type":"output","input":"s:y"})");
    require(std::abs(channels[0] - 0.7F) < 1e-6F,
            "CPU secondary channel output");
    const auto strength = make(R"("v":{"type":"value","value":2},
      "e":{"type":"emission","color":[0.1,0.2,0.3],"strength":"v"},
      "o":{"type":"output","input":"e","strength":"v"})");
    require(std::abs(strength[0] - 0.4F) < 1e-6F &&
                std::abs(strength[2] - 1.2F) < 1e-6F,
            "CPU shader strengths use linked values");
    for (const auto &test : world_node_cases()) {
        const auto graph = dcc::world::parse_graph(test.json, ".");
        const auto image = dcc::world::render(graph, 8, 4);
        require(image.size() == 8 * 4 * 3, test.name + " dimensions");
        require(std::all_of(image.begin(), image.end(),
                            [](float v) { return std::isfinite(v); }),
                test.name + " finite CPU panorama");
    }
}

int main() {
    cpu_primitives_are_evaluated();
    graphs_are_checked();
    skies_light_as_they_should();
    nodes_do_what_they_say();
    skybox_faces_point_the_right_way();
    shaders_are_written();
    nodes_are_described();
    sockets_convert();
    blender_nodes_are_written();
    groups_flatten();
    shaders_light();
    curves_map();
    camera_rays_differ();
    bypassed_nodes_pass_through();
    std::cout << "world graph tests passed\n";
    return 0;
}
