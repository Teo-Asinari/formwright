#pragma once

// Procedural materials in the style of Substance Designer: a directed graph of
// generator and filter nodes, evaluated on the CPU into tileable images, with
// named outputs that map onto PBR channels. A graph is plain data -- built in
// C++, from Python, or read from a JSON file -- so a material can be written
// as a program, versioned as text and rendered headless.
//
// Everything is resolution independent: sizes, radii and offsets are
// fractions of the image, so the same graph renders at 256 for a thumbnail
// and at 4096 for export and gives the same picture. Every generator tiles,
// and every filter samples with wrap-around, so the result repeats without a
// seam. Evaluation is deterministic: the same graph, size and inputs give the
// same floats at any thread count.

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dcc {

// A linear-float image: one channel (grayscale) or four (RGBA), row-major,
// row 0 at v = 0.
struct GraphImage {
    std::uint32_t width{}, height{};
    std::uint32_t channels{1};
    std::vector<float> pixels;

    GraphImage() = default;
    GraphImage(std::uint32_t w, std::uint32_t h, std::uint32_t c,
               float fill = 0.F);
    [[nodiscard]] bool gray() const noexcept { return channels == 1; }
    [[nodiscard]] std::size_t texels() const noexcept {
        return static_cast<std::size_t>(width) * height;
    }
    // Channel `c` of texel (x, y), coordinates wrapped. A grayscale image
    // answers its one value for red, green and blue, and 1 for alpha.
    [[nodiscard]] float at(std::int64_t x, std::int64_t y,
                           std::uint32_t c) const noexcept;
    // Bilinear, wrapped, at a UV position (texel centres at (i + 0.5) / size).
    [[nodiscard]] float sample(float u, float v,
                               std::uint32_t c) const noexcept;
    // RGBA of texel (x, y), gray expanded.
    [[nodiscard]] std::array<float, 4> rgba(std::int64_t x,
                                            std::int64_t y) const noexcept;
};

// Expand a linear graph image to RGBA16 for a UNORM GPU texture. Grayscale
// fills RGB and keeps alpha opaque; values outside [0, 1] are clamped.
[[nodiscard]] std::vector<std::uint16_t>
graph_image_rgba16(const GraphImage &image);

// A parameter value. Numbers and text are what they look like; a list holds a
// colour (3 or 4 numbers), a point, or the flattened stops of a gradient.
using GraphValue = std::variant<float, std::string, std::vector<float>>;

struct GraphNode {
    std::string id;
    std::string type;
    std::map<std::string, GraphValue> params;
    // Input port name -> id of the node that feeds it.
    std::map<std::string, std::string> inputs;
};

// The PBR channel names an output may use, matching PbrChannel plus the
// ambient occlusion map an exporter packs: base_color, roughness, metallic,
// normal, height, emissive, opacity, subsurface, ambient_occlusion. Other
// names are allowed and simply not bound to a channel.
struct MaterialGraph {
    std::string name;
    // Size render_material_graph uses when the caller does not pick one.
    std::uint32_t size{512};
    std::vector<GraphNode> nodes;
    // Output name -> node id.
    std::map<std::string, std::string> outputs;

    // Appends a node and returns its id; an empty `id` gets a fresh one.
    std::string add(std::string type, std::map<std::string, GraphValue> params,
                    std::map<std::string, std::string> inputs = {},
                    std::string id = {});
    void output(std::string channel, std::string node);
    [[nodiscard]] const GraphNode *find(std::string_view id) const noexcept;
};

// How many colours one color_match node may list.
inline constexpr std::size_t kColorMatchLimit = 16;

// What the catalog says about one node type, for validation, documentation
// and the Python keyword split between inputs and parameters.
struct GraphParamSpec {
    std::string name;
    GraphValue fallback;
    std::string doc;
    // For a text parameter, the values it accepts.
    std::vector<std::string> choices{};
};
struct GraphNodeSpec {
    std::string type;
    std::string category; // "generator", "filter", "blend", "input"
    std::vector<std::string> inputs;
    std::vector<GraphParamSpec> params;
    std::string doc;
};
[[nodiscard]] std::span<const GraphNodeSpec> material_node_catalog();
[[nodiscard]] const GraphNodeSpec *
find_material_node_spec(std::string_view type) noexcept;

// A node's parameter, or the catalog default when the node does not set it.
// The node's type must be in the catalog and `name` one of its parameters.
[[nodiscard]] const GraphValue &material_param(const GraphNode &,
                                               std::string_view name);

// Throws std::invalid_argument naming the node for: an unknown type, an
// unknown parameter or input port, an input that names no node, a duplicate
// id, a cycle, or an output that names no node.
void validate_material_graph(const MaterialGraph &);

// Images the graph's `input` nodes read: baked mesh maps such as
// "curvature", "ambient_occlusion", "position", "world_normal", "thickness"
// or "height", at any size (they are resampled). A missing one reads the
// node's `default` value, so a smart material still renders on a flat swatch.
using GraphInputs = std::map<std::string, GraphImage>;

// Stand-in baked maps for previewing a material on a swatch: a field of
// rounded blocks, with the "height", "curvature", "ambient_occlusion",
// "world_normal" and "thickness" maps a bake of it would give. Enough for
// edge-wear and cavity masks to show on a thumbnail.
[[nodiscard]] GraphInputs material_preview_inputs(std::uint32_t size);

// Renders every output at `size` x `size`. Normal outputs are tangent-space,
// OpenGL convention, encoded 0..1.
[[nodiscard]] std::map<std::string, GraphImage>
render_material_graph(const MaterialGraph &, std::uint32_t size,
                      const GraphInputs &inputs = {});
// Renders one node, for previews and tests.
[[nodiscard]] GraphImage render_material_node(const MaterialGraph &,
                                              std::string_view node,
                                              std::uint32_t size,
                                              const GraphInputs &inputs = {});

// Stable hash of the graph's content, for caches that re-render on change.
[[nodiscard]] std::uint64_t material_graph_hash(const MaterialGraph &);

// JSON form: {"format": "formwright.material/1", "name", "size", "nodes":
// [{"id", "type", "params", "inputs"}], "outputs"}. Parsing validates.
[[nodiscard]] std::string material_graph_to_json(const MaterialGraph &);
[[nodiscard]] MaterialGraph material_graph_from_json(std::string_view);

// 8-bit PNG of an image (gray stays one channel), clamped to 0..1.
void write_graph_image_png(const GraphImage &, const std::string &path);

} // namespace dcc
