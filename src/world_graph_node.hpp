#pragma once
// A parsed world graph's nodes, shared by the CPU renderer
// (world_graph.cpp) and the GLSL generator (world_graph_glsl.cpp).

#include "dcc/environment.hpp"
#include "dcc/world_graph.hpp"
#include "json_value.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcc::world {

enum class Kind : std::uint8_t {
    sky,
    gradient,
    image,
    skybox,
    noise,
    voronoi,
    stars,
    clouds,
    sun,
    moon,
    haze,
    lightning,
    cloud_volume,
    color_ramp,
    elevation,
    map_range,
    mix,
    rgb,
    output,
    // General-purpose primitives, evaluated on CPU and in generated GLSL,
    // composed in the World editor.
    direction,
    value,
    math,
    vector_math,
    smoothstep,
    clamp,
    hsv,
    separate,
    combine,
    angle,
    transform,
    plane,
    swirl,
    warp,
    // Additional shader nodes, supported by both World evaluators.
    gradient_texture,
    wave,
    magic,
    checker,
    brick,
    white_noise,
    invert,
    gamma,
    bright_contrast,
    rgb_to_bw,
    blackbody,
    wavelength,
    vector_rotate,
    // Shaders: light, as the World Output takes it.
    background,
    emission,
    add_shader,
    mix_shader,
    // Curves, drawn in the editor's curve widget.
    rgb_curves,
    float_curve,
    light_path,
    // Bypassed before a graph is read (bypass_nodes): never rendered.
    reroute
};

using Color = std::array<float, 3>;

// A link's source: a node, by its place in Graph::nodes, and which of its
// outputs (node_outputs' order).
struct Ref {
    std::size_t node{}, output{};
};

struct Graph::Node {
    std::string name;
    Kind kind{};
    std::map<std::string, json::Value, std::less<>> values;
    std::map<std::string, Ref, std::less<>> fields;
    std::map<std::string, Color, std::less<>> colors;
    std::vector<std::pair<float, Color>> stops;
    // A float curve's "curve", or RGB Curves' channels by name (c r g b);
    // a curve left out is the straight line from (0, 0) to (1, 1).
    std::map<std::string, CurvePoints, std::less<>> curves;
    // An image node's panorama; a skybox's six faces, +X -X +Y -Y +Z -Z.
    std::vector<std::shared_ptr<const EnvironmentImage>> images;
};

// What a parameter of a node fed by a link expects, and what an output
// gives: the GLSL writer and the CPU renderer convert between them.
[[nodiscard]] Socket param_socket(Kind kind, std::string_view key);
// The document with every group instance replaced by its group's nodes
// (world_graph_groups.cpp); a document with none is returned as it is.
// Throws std::invalid_argument naming the instance at fault.
using GroupParams = std::vector<ParamInfo> (*)(std::string_view);
[[nodiscard]] json::Value flatten_groups(const json::Value &doc,
                                         GroupParams params = node_params,
                                         bool image_constants = false);
// The document with every muted node and reroute taken out, as Blender
// evaluates them: what read one reads what it reads -- its first linked
// input -- or, when it reads nothing, keeps its own value. The editor's
// keys on a node ("mute", "hide") go too. In the groups' nodes as well.
[[nodiscard]] json::Value bypass_nodes(const json::Value &doc);
// The type's name in a file ("noise").
[[nodiscard]] const char *kind_name(Kind kind);
[[nodiscard]] Socket output_socket(Kind kind, std::size_t output);

// The noise's permutation for a seed: the CPU noise and the GLSL one read
// the same table, so a sky looks the same in both.
[[nodiscard]] std::array<std::uint8_t, 256> permutation(std::uint32_t seed);

} // namespace dcc::world
