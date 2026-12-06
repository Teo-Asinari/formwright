#pragma once
// The world as a node graph, written as text (a `.world.json` beside the
// project) rather than drawn: a physical sky, gradients, HDRIs and skybox
// images, procedural noise, stars and a cloud layer, mixed and graded. It
// renders to the equirect panorama both the Rendered viewport and the path
// tracer light by. The format is documented in docs/WORLD.md.

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dcc::world {

struct Graph {
    struct Node;
    std::vector<Node> nodes; // each after its inputs
    std::size_t output{};
    Graph();
    Graph(const Graph &);
    Graph(Graph &&) noexcept;
    Graph &operator=(const Graph &);
    Graph &operator=(Graph &&) noexcept;
    ~Graph();
};

// What a node type takes, for an editor: each parameter's name, what it
// accepts and what it is for.
enum class ParamKind : std::uint8_t {
    number,
    color,
    word,
    path,
    stops,
    faces,
    field,
    field_or_value,
    curve // a float curve's points, or an RGB Curves' four curves
};
// What flows along a link, as Blender types a socket: one number, a
// direction or coordinates, a linear RGB colour, or a shader -- light, as
// the World Output's Surface takes it. Every link carries three channels;
// one into a Value input is converted as Blender converts it -- a colour to
// its luminance, a vector to the average of its components -- and a Value
// into a colour or vector input is the same number in each channel. A
// colour into a Shader input is light of that colour; a Shader into any
// other input is no link at all, as Blender ignores one.
enum class Socket : std::uint8_t { value, vector, color, shader };
struct ParamInfo {
    std::string name;
    ParamKind kind{};
    std::string doc;
    Socket socket{}; // for a parameter a link can feed
};
// A node's output: its name in a link ("noise:color"), the label an editor
// shows, its type and what it carries.
struct OutputInfo {
    std::string name, label;
    Socket socket{};
    std::string doc;
};
[[nodiscard]] std::vector<std::string> node_types();
// Empty for an unknown type.
[[nodiscard]] std::vector<ParamInfo> node_params(std::string_view type);
// The first is the one a link that names no output reads. Empty for the
// output node and for an unknown type.
[[nodiscard]] std::vector<OutputInfo> node_outputs(std::string_view type);
// A link as written: "name" reads the node's first output, "name:output"
// the output named. `output` is empty when none is named.
struct LinkRef {
    std::string node, output;
};
[[nodiscard]] LinkRef parse_link(std::string_view text);
// What a node type does, a sentence or two; empty for an unknown type.
[[nodiscard]] std::string node_doc(std::string_view type);
// The blends a mix node knows.
[[nodiscard]] std::vector<std::string> blend_names();
// The words a node's word parameter accepts (a mix's blend, a math node's
// op, a separate node's channel); empty when it takes none.
[[nodiscard]] std::vector<std::string> word_choices(std::string_view type,
                                                    std::string_view key);

// A curve, as Blender's curve widget draws one: points [x, y] in 0..1,
// in order of x, joined by Bezier segments through Blender's auto handles
// (each point's handle along the line through its neighbours, the ends'
// toward the next point's handle), flat beyond the first and last. Two
// points are a straight line.
using CurvePoints = std::vector<std::array<float, 2>>;
// The curve's height at `x`: what the renderers and the editor all draw.
[[nodiscard]] float curve_at(const CurvePoints &points, float x);
// Each segment's two inner control points, x y x y: the handle leaving
// point i and the one entering point i + 1. A segment's handles are kept
// within its span of x, so it gives one height for each x.
[[nodiscard]] std::vector<std::array<float, 4>>
curve_handles(const CurvePoints &points);
// RGB Curves' curves, in its "curves": c (combined, applied first to every
// channel), then r, g and b.
inline constexpr std::array<const char *, 4> kCurveChannels{"c", "r", "g",
                                                            "b"};

// Reads a graph; image files are loaded now, relative to `folder`. Throws
// std::invalid_argument naming the node and key at fault, or
// std::runtime_error for a file that cannot be read.
[[nodiscard]] Graph parse_graph(std::string_view json,
                                const std::filesystem::path &folder);

// The world as linear RGB, three floats a texel, `height` rows of `width`,
// in the renderers' probe layout (realtime_render.hpp: zenith in row 0).
// `camera`: the world as camera rays see it, behind the scene, rather than
// as the light it casts -- what a Light Path's Is Camera Ray tells apart.
[[nodiscard]] std::vector<float> render(const Graph &graph,
                                        std::uint32_t width,
                                        std::uint32_t height,
                                        bool camera = false);
// Whether the graph reads Is Camera Ray: the world behind the scene then
// differs from the light it casts, and is drawn apart from it.
[[nodiscard]] bool reads_camera_ray(const Graph &graph);

// The world as GLSL, so a view can draw it per pixel at screen resolution
// instead of reading the panorama. `source` defines
//   vec3 world_radiance(vec3 d, float pixel, float jitter, float camera)
// for a world-space direction, the angle a pixel spans (radians), a 0..1
// per-pixel jitter for the cloud march, and 1 for a camera ray (the sky
// behind the scene) or 0 for the light it casts (a panorama baked to light
// by). It reads `world_perm`, a
// sampler2D of `perm` (256 texels a row, one row per noise seed, nearest),
// and `world_baked<i>`, the equirect panorama of node `baked[i]` from
// bake(), for the nodes that are drawn rather than evaluated (images,
// skyboxes, lightning). It also needs `equirect_uv(vec3)` from the caller.
struct Shader {
    std::string source;
    // The parameters, for `uniform float wp[]`: a graph that differs only
    // in its values gives the same source and new values.
    std::vector<float> values;
    std::vector<float> perm;
    std::uint32_t perm_rows{};
    std::vector<std::size_t> baked;
};
[[nodiscard]] Shader shader(const Graph &graph);

// One node's own panorama, its "input" taken as black, as render() lays it
// out.
[[nodiscard]] std::vector<float> bake(const Graph &graph, std::size_t node,
                                      std::uint32_t width,
                                      std::uint32_t height);

} // namespace dcc::world
