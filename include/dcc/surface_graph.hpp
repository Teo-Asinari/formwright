#pragma once
// A material's surface as a node graph, as Blender's Shader Editor draws one:
// a Principled BSDF and the other shaders, textures and converters that feed
// it, ending at a Material Output. The Shading workspace edits it.
//
// A graph is applied by baking: every renderer reads a draw's six maps and
// BSDF values, so what varies across the surface is evaluated per texel in UV
// space into those maps, and an Image Texture wired straight into an input
// binds its map untouched. The format and its limits are in
// docs/SHADING_WORKSPACE.md.

#include "dcc/preview_io.hpp"
#include "dcc/world_graph.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace dcc::surface {

[[nodiscard]] std::vector<std::string> node_types();
[[nodiscard]] std::vector<world::ParamInfo> node_params(std::string_view type);
[[nodiscard]] std::vector<world::OutputInfo>
node_outputs(std::string_view type);
[[nodiscard]] std::string node_doc(std::string_view type);
[[nodiscard]] std::vector<std::string> word_choices(std::string_view type,
                                                    std::string_view key);
// A number's useful slider and its default; a colour's or vector's default.
struct NumberRange {
    float lo{0.F}, hi{1.F}, fallback{0.F};
};
[[nodiscard]] NumberRange number_range(std::string_view type,
                                       std::string_view key);
[[nodiscard]] std::array<float, 3> color_default(std::string_view type,
                                                 std::string_view key);

struct Graph {
    struct Impl;
    std::shared_ptr<const Impl> impl;
};

// Reads a graph; image files are loaded now, relative to `folder`. An image
// named "#3" is scene texture 3. Throws std::invalid_argument naming the node
// and key at fault, or std::runtime_error for a file that cannot be read.
[[nodiscard]] Graph parse_graph(std::string_view json,
                                const std::filesystem::path &folder);

// The graph that shows what draw `draw` already is: a Principled BSDF with its
// values, and an Image Texture for each of its maps.
[[nodiscard]] std::string starter_graph(const PreviewDraw &draw);

// A bake in two steps, so the slow one can leave the UI thread: bake_graph
// reads `scene` and changes nothing; apply_bake puts the result in the scene.
struct Bake {
    bool cancelled{};
    std::size_t material{};
    std::uint32_t size{};
    PreviewMaterial values; // its textures: a bound map, or -1
    std::array<std::vector<std::uint8_t>, kPreviewChannelCount> pixels;
};
// A scene holding only what bake_graph reads of `scene`, to hand to another
// thread. `stamp` names the geometry as it stands (0 for no caching): the
// surface in UV space is kept per stamp and size, as a drag would otherwise
// rasterize a heavy mesh on every step, and a kept one needs no copy.
[[nodiscard]] PreviewScene bake_source(const PreviewScene &scene,
                                       std::size_t material,
                                       const Graph &graph, std::uint32_t size,
                                       std::uint64_t stamp);
// `cancel`, when set, abandons the bake early.
[[nodiscard]] Bake bake_graph(const PreviewScene &scene, std::size_t material,
                              const Graph &graph, std::uint32_t size,
                              std::uint64_t stamp = 0,
                              const std::atomic<bool> *cancel = nullptr);
std::vector<std::int32_t> apply_bake(PreviewScene &scene, Bake &&bake,
                                     std::set<std::int32_t> &owned);

// Bakes `graph` at `size` into material `material` and every draw using it.
// `owned` holds the scene textures earlier bakes made, which a new bake
// overwrites instead of adding more; no other texture is ever overwritten.
// Returns the scene textures whose pixels changed.
std::vector<std::int32_t> apply_graph(PreviewScene &scene,
                                      std::size_t material, const Graph &graph,
                                      std::uint32_t size,
                                      std::set<std::int32_t> &owned);

} // namespace dcc::surface
