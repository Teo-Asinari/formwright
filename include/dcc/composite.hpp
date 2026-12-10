#pragma once
// The compositor: Blender's post-processing node graph, written as text
// (a `.compositor.json` beside the project) rather than drawn. It runs on a
// render's linear passes, before exposure and the view transform, as
// Blender's compositor runs before its view transform. The format is
// documented in docs/COMPOSITOR.md.

#include "dcc/color_management.hpp"
#include "dcc/path_trace.hpp"
#include "dcc/world_graph.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dcc::composite {

// Linear RGBA, premultiplied by alpha, top row first.
struct Image {
    std::uint32_t width{}, height{};
    std::vector<float> rgba;
};

// What the Render Layers node offers: the combined image and the passes the
// path tracer records. Depth is the camera distance in R, G and B alike, the
// normal is -1..1; every pass carries the coverage in alpha. The rest are
// TracePasses' Blender passes, empty (black) when the render made none.
struct Inputs {
    Image combined{}, albedo{}, normal{}, depth{};
    Image emission{}, diffuse_direct{}, diffuse_indirect{}, diffuse_color{},
        glossy_direct{}, glossy_indirect{}, glossy_color{}, ao{}, mist{},
        object_index{}, material_index{};
    std::vector<CryptoLayer> crypto{};
};

// A parsed graph, its nodes in an order where each comes after its inputs.
struct Graph {
    struct Node;
    std::vector<Node> nodes;
    // The Composite node's index.
    std::size_t output{};
    std::filesystem::path folder;
    Graph();
    Graph(const Graph &);
    Graph(Graph &&) noexcept;
    Graph &operator=(const Graph &);
    Graph &operator=(Graph &&) noexcept;
    ~Graph();
};

// Reads a graph. Throws std::invalid_argument naming the node and key at
// fault: an unknown node type or parameter, a value of the wrong kind, an
// input that names no node or output, a cycle, or no Composite node.
[[nodiscard]] Graph parse_graph(std::string_view json,
                                const std::filesystem::path &folder = {});

// Runs the graph. Every image is the size of `inputs.combined`.
// `output_node` names a node to show instead of Composite; "name:k" shows
// its k-th output.
[[nodiscard]] Image run(const Graph &graph, const Inputs &inputs,
                        std::string_view output_node = {});
// Every node's outputs, by node, in the order node_names gives: what the
// editor's node previews show.
[[nodiscard]] std::vector<std::vector<Image>> run_all(const Graph &graph,
                                                      const Inputs &inputs);
[[nodiscard]] std::vector<std::string> node_names(const Graph &graph);
// The inputs box-filtered to at most `side` pixels on the longer edge.
[[nodiscard]] Inputs shrink(const Inputs &inputs, std::uint32_t side);
[[nodiscard]] std::vector<std::string> viewer_names(const Graph &graph);
[[nodiscard]] std::vector<std::filesystem::path>
file_output_paths(const Graph &graph);
[[nodiscard]] bool has_file_outputs(const Graph &graph);
// Explicit File Output export. Ordinary evaluation never writes files.
[[nodiscard]] std::vector<std::filesystem::path>
write_outputs(const Graph &graph, const Inputs &inputs,
              const TraceDisplay &display);

// A render's passes as the Render Layers node's inputs.
[[nodiscard]] Inputs inputs_from(const TracePasses &passes);
// Whether the graph reads a pass beyond image, alpha, albedo, normal and
// depth, which a render then has to make (make_trace_film's `passes`).
[[nodiscard]] bool reads_passes(const Graph &graph);
[[nodiscard]] bool reads_crypto(const Graph &graph);

// The node types and each one's parameters, for messages and the docs.
[[nodiscard]] std::string describe_nodes();

// What an editor needs to draw a node, in the world graph's terms so the
// World editor edits a compositor too: an image link is a Color socket, a
// flag a word ("true", "false"), a curve's points a curve. Each is empty
// for an unknown type. A muted node ("mute": true) and a node of type
// "reroute" are taken out before a graph is read, as the World editor's are.
[[nodiscard]] std::vector<std::string> node_types();
[[nodiscard]] std::vector<world::ParamInfo> node_params(std::string_view type);
[[nodiscard]] std::vector<world::OutputInfo>
node_outputs(std::string_view type);
[[nodiscard]] std::string node_doc(std::string_view type);
[[nodiscard]] std::vector<std::string> word_choices(std::string_view type,
                                                    std::string_view key);

} // namespace dcc::composite
