#pragma once

#include "dcc/core.hpp"
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dcc {

enum class PbrChannel : std::uint8_t {
    base_color,
    roughness,
    metallic,
    normal,
    height,
    emissive,
    opacity,
    subsurface,
    count
};
// The first four are the original fixed-function modes and keep their exact
// premultiplied forms; the rest are the separable W3C compositing modes.
// Values are stored in project files, so new modes only ever append.
enum class LayerBlend : std::uint8_t {
    normal,
    multiply,
    add,
    screen,
    overlay,
    soft_light,
    darken,
    lighten,
    difference,
    subtract,
    count
};
[[nodiscard]] const char *layer_blend_name(LayerBlend) noexcept;
// One premultiplied texel of `src` over `dst` in `mode`: the formula the GPU
// composite and every CPU flattener share.
struct PremultipliedRgba {
    float r{}, g{}, b{}, a{};
};
[[nodiscard]] PremultipliedRgba blend_premultiplied(PremultipliedRgba dst,
                                                    PremultipliedRgba src,
                                                    LayerBlend mode) noexcept;
using LayerId = std::uint64_t;

struct PbrValue {
    std::array<float, 4> base_color{0.8F, 0.8F, 0.8F, 1.F};
    float roughness{0.5F};
    float metallic{};
    std::array<float, 3> normal{0.5F, 0.5F, 1.F};
    float height{};
    std::array<float, 3> emissive{};
    float opacity{1.F};
};

struct TextureLayer {
    LayerId id{};
    std::string name;
    bool group{};
    std::optional<LayerId> parent;
    LayerBlend blend{LayerBlend::normal};
    float opacity{1.F};
    std::array<bool, static_cast<std::size_t>(PbrChannel::count)> visible{};
    std::vector<float> mask; // one value per texel
    std::array<std::vector<float>, static_cast<std::size_t>(PbrChannel::count)>
        pixels;
};

// Linear-float, nondestructive material document. Channels always use four
// components internally, allowing one compositor and deterministic
// persistence.
class PbrMaterialDocument {
  public:
    PbrMaterialDocument(std::uint32_t width, std::uint32_t height);
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] const std::vector<TextureLayer> &layers() const noexcept {
        return layers_;
    }
    [[nodiscard]] std::vector<TextureLayer> &layers() noexcept {
        return layers_;
    }
    LayerId add_layer(std::string name, std::optional<LayerId> parent = {});
    LayerId add_group(std::string name, std::optional<LayerId> parent = {});
    void move_layer(LayerId, std::size_t);
    void remove_layer(LayerId);
    [[nodiscard]] std::vector<float> composite(PbrChannel) const;
    [[nodiscard]] std::vector<std::uint8_t> composite_rgba8(PbrChannel) const;

  private:
    std::uint32_t width_{}, height_{};
    LayerId next_id_{1};
    std::vector<TextureLayer> layers_;
};

enum class BrushShape : std::uint8_t { circle, square };
struct PaintBrush {
    float radius{12.F};
    float hardness{0.7F};
    float opacity{1.F};
    float spacing{0.2F};
    BrushShape shape{BrushShape::circle};
};
struct PaintPoint {
    float u{}, v{}, pressure{1.F};
};
struct PaintStroke {
    LayerId layer{};
    PbrChannel channel{PbrChannel::base_color};
    PaintBrush brush{};
    std::array<float, 4> value{1.0F, 1.0F, 1.0F, 1.0F};
    std::vector<PaintPoint> points;
};
struct PaintResult {
    ImageRegion dirty{};
    std::size_t dabs{};
};

// Deterministic CPU reference. UVs wrap, so a dab crossing a border paints the
// opposite edge (the seam-safe behavior expected for repeating textures).
[[nodiscard]] PaintResult paint_stroke(PbrMaterialDocument &,
                                       const PaintStroke &);

// --- UV island seams ------------------------------------------------------
// The wrap above is the 0..1 border; it says nothing about where an unwrap cut
// the surface. Two triangles adjacent in 3D can land on opposite sides of the
// atlas, so a dab near an island edge paints one side and leaves the other
// bare, which reads as a hard line on the shaded mesh.

// Position plus UV, the whole of what seam derivation needs. Declared here
// rather than taken as PreviewVertex so this header keeps depending on nothing
// but core.hpp; a PreviewScene caller copies its vertices in.
struct SeamVertex {
    Vec3 position{};
    float u{}, v{};
};

// Build a deterministic single-chart planar unwrap in-place. This is a useful
// authoring fallback for meshes without UVs (and for quick re-projection after
// editing). The dominant geometric axis is dropped, then the remaining bounds
// are normalized into the unit square. Degenerate extents are centered rather
// than producing NaNs. The function returns the number of valid triangles that
// can receive UVs; indices outside the vertex span are ignored.
[[nodiscard]] std::size_t
unwrap_planar_uvs(std::span<SeamVertex> vertices,
                  std::span<const std::uint32_t> indices);

// The Smart UV Project unwrap (Alt+U). Triangles facing the same way -- the
// nearest of the six axis directions -- join one chart across every edge the
// surface shares that is not in `cuts` (marked seams, as position pairs); a
// chart of fewer than 16 triangles joins a neighbour whose direction all of
// its triangles still face within about 70 degrees. Each chart is projected
// flat along its axis, so no triangle degenerates or mirrors, and the charts
// are packed into the unit square at one common scale with a gutter between
// them, so a texel covers the same area of surface wherever its chart faces
// the axis. Linear in the mesh and deterministic. A chart whose surface curves
// back over itself along its axis can overlap itself; nothing else overlaps.
enum class UvUnwrapMethod { strict_seams, smart_project, automatic_xatlas };

struct ChartUnwrap {
    // One vertex per (chart, input vertex) the triangles use: the input's
    // position and a new UV. `source` names the input vertex each one copies.
    std::vector<SeamVertex> vertices;
    std::vector<std::uint32_t> source;
    // The input triangles, in input order, over the new vertices.
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triangle_charts;
    std::size_t charts{};
};
// Throws std::invalid_argument when `indices` is not whole triangles or names
// a vertex past the end of `vertices`.
[[nodiscard]] ChartUnwrap
unwrap_charts(std::span<const SeamVertex> vertices,
              std::span<const std::uint32_t> indices,
              std::span<const std::array<Vec3, 2>> cuts = {});

// The unwrap Shift+U makes, by xatlas: charts grown by normal deviation and
// boundary straightness, flattened by least-squares conformal maps (so a
// curved surface is not projected but unfolded), and packed for a
// `resolution`-texel square with a few texels of gutter. Slower than
// unwrap_charts and far less stretched. A marked seam is honoured where the
// seams close off a region of the surface -- charts never cross from one
// region into another -- while a slit that encloses nothing is left to
// xatlas, which may or may not cut there. Single-threaded and deterministic
// for a given build; the same result shape as unwrap_charts, and a
// triangle xatlas leaves out of every chart (a degenerate one) takes chart 0
// at UV (0, 0). Throws std::invalid_argument as unwrap_charts does.
//
// Time grows with the triangle count times the size of a chart, since xatlas
// re-checks a whole chart each time it adds a face: about 0.3 s at 20k
// triangles and 20 s at 80k. `progress`, when given, is called on the
// caller's thread with the fraction done (0 to 1); returning false cancels,
// and the unwrap comes back with no charts.
// How unwrap_xatlas grows charts and packs them; the defaults are what
// Shift+U uses. Chart growth stops where a face's cost -- its deviation from
// the chart's normal, the chart's roundness and the straightness of its
// boundary, each weighted -- passes `max_cost`; higher lets charts grow
// larger at more stretch. `rotate` lets the packer turn a chart a quarter
// turn (a true rotation: the vendored xatlas is patched, it mirrored) --
// but long thin charts have come out overlapping their neighbours with it,
// so it stays off until that is found.
struct XatlasOptions {
    float max_cost = 2.F;
    float normal_deviation_weight = 2.F;
    float roundness_weight = 0.01F;
    float straightness_weight = 6.F;
    std::uint32_t max_iterations = 1;
    std::uint32_t padding = 2;
    bool brute_force = false;
    bool rotate = false;
};
[[nodiscard]] ChartUnwrap
unwrap_xatlas(std::span<const SeamVertex> vertices,
              std::span<const std::uint32_t> indices,
              std::span<const std::array<Vec3, 2>> cuts = {},
              std::uint32_t resolution = 2048,
              const std::function<bool(float)> &progress = {},
              const XatlasOptions &options = {});

// Packs charts already flattened -- `unwrap`'s UVs, one texel density across
// all its charts, any scale -- into the unit square for a `resolution`
// atlas, by xatlas's packer with `options`' padding, brute force and
// rotation (its chart options are not used). Charts, sources and triangle
// order are kept, except that a chart xatlas drops as degenerate (one
// sliver far under a texel) shrinks to a point on a neighbouring chart and
// joins it. Returns an empty result if packing cannot keep the surface.
[[nodiscard]] ChartUnwrap pack_chart_unwrap(const ChartUnwrap &unwrap,
                                            std::uint32_t resolution = 2048,
                                            const XatlasOptions &options = {});

// Packs charts already flattened, as pack_chart_unwrap does, by a packer of
// our own: each chart turned to its smallest bounding rectangle and tried in
// four quarter turns, dropped largest first onto a skyline of the columns
// filled so far, at the largest scale that fits the unit square. `padding`
// is the gutter in texels of a `resolution` atlas. Space under an
// overhang is not reused.
[[nodiscard]] ChartUnwrap pack_charts_skyline(const ChartUnwrap &unwrap,
                                              std::uint32_t resolution = 2048,
                                              std::uint32_t padding = 2);

// The export unwrap for sculpts: large, curved charts. xatlas's charts --
// near-flat, so a lumpy surface comes out in hundreds -- are merged with
// their neighbours, longest shared border first, wherever the merged patch
// is still a disk that flattens conformally (as unwrap_seams_strict does)
// without folding and within the stretch limits; then packed. A chart that
// will not flatten on its own keeps its seed UVs and is not merged. Same
// result shape and contract as unwrap_xatlas; `progress` likewise.
struct MergedUnwrapOptions {
    // The charts merging starts from: xatlas's (near-flat, slower to make)
    // or Smart UV Project's axis charts (more of them, made in a moment).
    enum class Seeds : std::uint8_t { xatlas, axis };
    Seeds seeds = Seeds::xatlas;
    // The most stretch a merged chart may have: area-weighted mean and 95th
    // percentile (1 is none).
    float max_mean_stretch = 1.05F;
    float max_p95_stretch = 1.15F;
    // The most the texel size may vary across a merged chart: the
    // area-weighted standard deviation of log2 texel density, in octaves.
    // Stretch alone does not see it: a conformal map keeps shapes, not
    // sizes, so a limb flattened with its body can come out smaller.
    float max_density_spread = 0.15F;
    // The most any one triangle of a merged chart may stretch: the mean
    // and percentile limits let a few near-folds through at a patch's rim.
    float max_triangle_stretch = 4.F;
    // The relative residual each flattening is solved to.
    double solve_tolerance = 1e-12;
    // A trial merge relaxes only the vertices this many edges or fewer from
    // the seam, holding the rest of both charts where they lie.
    int seam_rings = 4;
    // Packing. Brute-force placement tries every position, so its cost
    // grows with the packing grid's area: `pack_resolution` (0: the
    // atlas's) packs on a coarser grid, padding scaled to keep the gutter.
    std::uint32_t padding = 2;
    bool brute_force = false;
    // Off: the patched quarter turn overlaps some long thin charts (see
    // UV_UNWRAP_BASELINE.md), and gained no fill.
    bool rotate = false;
    std::uint32_t pack_resolution = 0;
    // Pack with pack_charts_skyline rather than xatlas's packer (which the
    // options above configure). Off: measured 2026-11-22 it filled less
    // than xatlas's random placement on four of six meshes -- the room
    // under an overhang it cannot reuse matters on merged charts.
    bool skyline = false;
    // Where given, what the run did and where its time went.
    struct Stats {
        std::size_t start_charts{}, flattens{}, flattened_triangles{},
            merges{}, not_disks{}, folds{}, stretched{}, uneven{}, relaxes{},
            polished{};
        double relax_ms{};
        // Each final chart: whether it kept its seed UVs, its faces, and
        // its worst triangle's stretch, measured from its final corners.
        struct Chart {
            bool seed{};
            std::size_t faces{};
            double worst{};
        };
        std::vector<Chart> charts;
        double xatlas_ms{}, flatten_ms{}, pack_ms{};
    };
    Stats *stats = nullptr;
};
[[nodiscard]] ChartUnwrap
unwrap_merged(std::span<const SeamVertex> vertices,
              std::span<const std::uint32_t> indices,
              std::span<const std::array<Vec3, 2>> cuts = {},
              std::uint32_t resolution = 2048,
              const std::function<bool(float)> &progress = {},
              const MergedUnwrapOptions &options = {});

// Split corner fans at every marked edge, flatten each resulting disk using
// least-squares conformal maps, then pack without generating further cuts.
// Existing open boundaries are retained. Closed/non-disk patches, degenerate
// or non-manifold geometry, and failed/folded solutions throw invalid_argument
// with an actionable diagnostic. Inputs are never mutated. Cancellation
// returns an empty result, as unwrap_xatlas does.
[[nodiscard]] ChartUnwrap
unwrap_seams_strict(std::span<const SeamVertex> vertices,
                    std::span<const std::uint32_t> indices,
                    std::span<const std::array<Vec3, 2>> cuts = {},
                    std::uint32_t resolution = 2048,
                    const std::function<bool(float)> &progress = {});

// One mesh edge two triangles share in 3D but that the unwrap tore apart in
// UV. `a`/`b` are that edge as it appears on each island, endpoints in
// matching order (both keyed off the same welded 3D endpoint), and
// `*_interior` is +1 when that side's triangle lies left of its own e0->e1.
// The interior signs are what let the paint path send island A's *outside* to
// island B's *inside* without assuming consistent winding or non-mirrored
// islands. `p0`/`p1` are the welded 3D endpoints the cut runs along, matching
// a0/b0 and a1/b1; the CPU path has no use for them, but a GPU skirt pass
// needs a world position per seam texel and only this derivation knows it.
struct UvSeamEdge {
    std::array<float, 2> a0{}, a1{}, b0{}, b1{};
    float a_interior{1.F}, b_interior{1.F};
    Vec3 p0{}, p1{};
};
struct UvSeamMap {
    std::vector<UvSeamEdge> edges;
    [[nodiscard]] bool empty() const noexcept { return edges.empty(); }
};

// Welds vertices by position, then reports every welded edge whose two uses
// disagree on UV. `weld_epsilon` is in scene units: seam duplicates normally
// share bit-identical positions, so the tolerance only has to absorb an
// exporter's round trip, and staying small keeps genuinely distinct surfaces
// from fusing. `uv_epsilon` decides "same UV"; it sits far below one texel of
// any plausible atlas. Output order is deterministic for a given input.
[[nodiscard]] UvSeamMap
build_uv_seam_map(std::span<const SeamVertex> vertices,
                  std::span<const std::uint32_t> indices,
                  float weld_epsilon = 1e-4F, float uv_epsilon = 1e-6F);

// One triangle UV edge with no second triangle covering its far side, i.e. a
// UV island border. A seam cut yields two of these, one per island; an open
// mesh boundary yields one, and is just as much a border even though no seam
// pairs with it. `interior` is +1 when the owning triangle lies left of
// e0->e1, so the outward normal is `-interior * perp_left(e1 - e0)`. `p0`/`p1`
// are the 3D endpoints, in the same order as e0/e1.
struct UvIslandEdge {
    std::array<float, 2> e0{}, e1{};
    float interior{1.F};
    Vec3 p0{}, p1{};
    // Which connected component of the unwrap owns this border. Ids are
    // compact and assigned in a deterministic order, so they are stable enough
    // to colour by but carry no meaning beyond "these edges bound the same
    // island".
    std::uint32_t island{};
    // Whether the surface continues across this border in 3D. True is a seam
    // -- the unwrap cut a join that is still there on the mesh, which is the
    // case the skirt pass exists for. False is an open mesh boundary, where
    // the surface simply ends and there is nothing on the other side to match.
    bool seam{};
};

// The unwrap as a whole, for callers that want to show it rather than paint
// across it. `edges` is exactly what build_uv_island_border returns.
struct UvIslandLayout {
    std::vector<UvIslandEdge> edges;
    // Island id for each input triangle, in index-triplet order. Degenerate UV
    // triangles use UINT32_MAX and are omitted from island coloring.
    std::vector<std::uint32_t> triangle_islands;
    // Connected components of the unwrap. Counted over components, not over
    // distinct edge.island values, because an overlapping unwrap can hide a
    // border and leave an island with no edge of its own.
    std::size_t islands{};
    // Triangles covering a non-zero UV area. Zero is a different answer from
    // "one island, no seams": it means the mesh carries no usable unwrap at
    // all, which is what an OBJ with no `vt` gives, and a caller has to say so
    // rather than draw an empty atlas and look broken.
    std::size_t textured_triangles{};
};

// Numeric diagnostics for one connected UV island. Surface area uses the
// mesh's position units; UV area uses the unit-square atlas. Stretch is the
// worst ratio between the two principal UV scales of any valid triangle, so a
// similarity mapping is 1 and directional distortion is greater than 1.
struct UvIslandMetrics {
    double surface_area{};
    double uv_area{};
    double max_stretch{};
    std::size_t triangles{};

    [[nodiscard]] double
    texels_per_unit(std::uint32_t resolution) const noexcept;
    [[nodiscard]] bool valid() const noexcept;
};

// islands_density is the checker over the model tinted by island hue; density
// is the checker tinted by deviation from the reference density. Appended
// last so saved and scripted mode numbers keep their meaning.
enum class UvVisualization { islands, density, stretch, islands_density };
// Column-major linear transform from mesh positions to displayed source units.
// Translation has no effect on density or distortion.
struct UvMetricTransform {
    std::array<double, 9> linear{1, 0, 0, 0, 1, 0, 0, 0, 1};
};
struct UvTriangleMetrics {
    double surface_area{}, uv_area{}, stretch{};
    [[nodiscard]] double density() const noexcept;
    [[nodiscard]] bool valid() const noexcept;
};
// One entry per input triangle, including zero/invalid entries. No mutation.
[[nodiscard]] std::vector<UvTriangleMetrics>
measure_uv_triangles(std::span<const SeamVertex>,
                     std::span<const std::uint32_t>,
                     const UvMetricTransform &transform = {});
[[nodiscard]] double
    uv_average_density(std::span<const UvTriangleMetrics>) noexcept;
// HSV value: density 1/4x..4x the reference maps dark..bright, with 1x at
// 0.65. Stretch maps 1x bright to 16x dark. Invalid entries return zero and
// are displayed separately in magenta. These rules also live in the shader.
[[nodiscard]] float uv_diagnostic_value(UvVisualization,
                                        const UvTriangleMetrics &,
                                        double density_reference) noexcept;
// The Texel Density tint: white at the reference density, drifting to blue
// below it and to red above it, saturating two octaves (4x) away. Multiplies
// the checker, so the squares' size and their colour say the same thing. A
// non-positive or non-finite density or reference reads as neutral white.
// Mirrored in the atlas shader (viewport_gl.cpp, density_tint).
inline constexpr std::array<float, 3> kUvDensityBelow{0.45F, 0.62F, 1.F};
inline constexpr std::array<float, 3> kUvDensityAbove{1.F, 0.5F, 0.42F};
inline constexpr double kUvDensityTintOctaves = 2;
[[nodiscard]] std::array<float, 3> uv_density_tint(double density,
                                                   double reference) noexcept;

// Measures every island in one triangle pass. Invalid indices and triangles
// without a valid island id are ignored. Degenerate geometry still contributes
// UV area but cannot produce a density or stretch value.
[[nodiscard]] std::vector<UvIslandMetrics>
measure_uv_islands(std::span<const SeamVertex> vertices,
                   std::span<const std::uint32_t> indices,
                   std::span<const std::uint32_t> triangle_islands,
                   std::size_t island_count);

// A geometric edge in a shortest UV seam path. Endpoints are welded mesh
// positions, so imported vertices duplicated for different UV corners still
// belong to one path graph.
struct UvPathEdge {
    Vec3 p0{}, p1{};
    auto operator<=>(const UvPathEdge &) const = default;
};

// The welded triangle-edge graph a seam path walks, built once and queried
// many times. Building it is the expensive half of a shortest-path query --
// welding every UV corner and deduplicating every triangle edge is linear in
// the whole mesh -- and an interactive tool asks for a path on every mouse
// motion, so the two halves are separable here. The viewport keeps one of
// these per mesh and rebuilds it only when the geometry changes.
//
// Vertex ids are indices into the `vertices` span the graph was built from;
// UV-corner duplicates of one position resolve to the same graph node, which
// is what lets a path cross a seam the importer already split.
class UvPathGraph {
  public:
    UvPathGraph() = default;
    UvPathGraph(std::span<const SeamVertex> vertices,
                std::span<const std::uint32_t> indices, bool topology = false);

    [[nodiscard]] bool empty() const noexcept { return positions_.empty(); }
    [[nodiscard]] std::size_t corner_count() const noexcept {
        return weld_.size();
    }
    // Position of the graph node a corner welds to, for callers that want to
    // draw the vertex a pick landed on rather than the corner it came from.
    [[nodiscard]] Vec3 welded_position(std::uint32_t corner) const;
    // Shortest path from `start` to `target`, both corner indices. Ordered
    // from start to target, empty when the endpoints weld together or no path
    // exists.
    [[nodiscard]] std::vector<UvPathEdge>
    shortest_path(std::uint32_t start, std::uint32_t target) const;

  private:
    // Adjacency in CSR form: neighbours of node v are [offsets_[v],
    // offsets_[v+1]).
    std::vector<Vec3> positions_;
    std::vector<std::uint32_t> weld_;
    std::vector<std::uint32_t> offsets_;
    std::vector<std::uint32_t> neighbours_;
    std::vector<float> costs_;
};

// Find a shortest path on the triangle edge graph. LENGTH uses 3D edge length;
// TOPOLOGY assigns every edge unit cost. `start` and `target` are indices into
// vertices and may be UV-corner duplicates. The returned edges are ordered
// from start to target and are empty when the endpoints coincide or no path
// exists. This is the testable core used by the interactive viewport tool.
// One-shot convenience over UvPathGraph: it builds a graph and throws it away,
// so a caller asking repeatedly about one mesh should keep the graph instead.
[[nodiscard]] std::vector<UvPathEdge>
uv_shortest_path(std::span<const SeamVertex> vertices,
                 std::span<const std::uint32_t> indices, std::uint32_t start,
                 std::uint32_t target, bool topology = false);

// Every island border edge, found by welding UV positions and counting how
// many triangles use each UV edge: one use is a border, two is interior. This
// is a UV-space question, not a 3D one -- a seam's two sides carry different
// UVs and so key differently, each with a single use, while an edge two
// triangles agree on carries the same key twice. Open surface boundaries are
// recovered from 3D adjacency as well, so an overlapping triangle cannot hide
// the place where the surface actually ends. Interior borders in a
// deliberately overlapping unwrap remain ambiguous and are reported only when
// their UV edge is visible. Complements build_uv_seam_map rather than
// replacing it: this says where a border is, the seam map says which two
// borders are the same 3D edge. Output order is deterministic for a given
// input.
[[nodiscard]] std::vector<UvIslandEdge>
build_uv_island_border(std::span<const SeamVertex> vertices,
                       std::span<const std::uint32_t> indices,
                       float uv_epsilon = 1e-6F);

// The same derivation, plus what only it is in a position to answer: which
// island each border belongs to, whether the border is a seam or an open
// boundary, and how many islands there are. Telling a seam from a boundary
// needs the 3D adjacency the border pass does not otherwise build, which is
// why `weld_epsilon` appears here and means what it means in
// build_uv_seam_map. build_uv_island_border is this function's `edges`.
[[nodiscard]] UvIslandLayout
build_uv_island_layout(std::span<const SeamVertex> vertices,
                       std::span<const std::uint32_t> indices,
                       float uv_epsilon = 1e-6F, float weld_epsilon = 1e-4F);

// --- editing an unwrap -----------------------------------------------------
// Which island a point in the atlas lands in: the triangle under it decides,
// so a point in the gutter between islands belongs to none and the result is
// UINT32_MAX. `triangle_islands` is what build_uv_island_layout reported for
// these same triangles. Overlapping islands resolve to the lowest island id,
// so a click is a function of the layout and not of triangle order.
[[nodiscard]] std::uint32_t
uv_island_at(std::span<const SeamVertex> vertices,
             std::span<const std::uint32_t> indices,
             std::span<const std::uint32_t> triangle_islands, float u,
             float v);

// An island's geometric centre: the area-weighted centroid of its UV
// triangles, which is where its gizmo sits and what a rotation or a scale
// turns about. The centroid rather than the middle of the bounding box,
// because only the centroid stays put under its own rotation -- a box grows
// lopsidedly around anything that is not symmetric, and the island would creep
// with every turn. Falls back to the middle of the bounding box for an island
// that covers no area, and {0, 0} for one with no triangles at all.
[[nodiscard]] std::array<float, 2>
uv_island_centre(std::span<const SeamVertex> vertices,
                 std::span<const std::uint32_t> indices,
                 std::span<const std::uint32_t> triangle_islands,
                 std::uint32_t island);

// One island edit: turn and scale about the centre, then move. Applied as one
// step so a drag is one undoable operation rather than three.
struct UvIslandTransform {
    float move_u{}, move_v{};
    float turns{}; // radians, counter-clockwise in UV
    float scale{1.F};
};

// Rewrites the UVs of the vertices this island's triangles use, and nothing
// else; returns how many vertices moved. A vertex shared with another island
// moves too -- unwrap_charts never shares one, but an imported atlas can --
// and islands may leave the unit square, which is wasted texture rather than
// an error.
std::size_t apply_uv_island_transform(
    std::span<SeamVertex> vertices, std::span<const std::uint32_t> indices,
    std::span<const std::uint32_t> triangle_islands, std::uint32_t island,
    const UvIslandTransform &transform, std::array<float, 2> centre);

// What an atlas view draws, built when the layout changes rather than per
// frame: the packed triangles, and the island borders as line segments. A
// panel that rebuilds this only on a change costs nothing per frame, where one
// UI triangle per mesh triangle per frame costs about 100 MB of vertices a
// frame on a million-triangle mesh.
struct UvAtlasGeometry {
    // Three per triangle that covers texels: u, v, and the island it belongs
    // to.
    std::vector<std::array<float, 3>> fill;
    // Two per border segment: u, v, and what the border is -- 0 an open mesh
    // boundary, 1 a seam the unwrap cut, 2 a seam the user marked.
    std::vector<std::array<float, 3>> lines;
};
[[nodiscard]] UvAtlasGeometry
build_uv_atlas_geometry(std::span<const SeamVertex> vertices,
                        std::span<const std::uint32_t> indices,
                        const UvIslandLayout &layout,
                        std::span<const std::array<Vec3, 2>> marked = {});

// Same contract as paint_stroke above, plus conservative seam paint: a dab
// that reaches a seam edge is also stamped onto the mated island through that
// edge's similarity transform, so the texels behind the cut receive the same
// values. `gutter_texels` is how far past the mated island's border the mirror
// is still applied -- overshoot lands in the atlas gutter, which costs
// nothing, while undershoot is exactly the seam. Two texels covers a bilinear
// footprint. `PaintResult::dirty` spans the mirrored texels too.
[[nodiscard]] PaintResult paint_stroke(PbrMaterialDocument &,
                                       const PaintStroke &, const UvSeamMap &,
                                       float gutter_texels = 2.F);

// Optional accelerators implement the same sampled-dab contract; callers can
// always fall back to paint_stroke when no graphics context exists.
class GpuPaintBackend {
  public:
    virtual ~GpuPaintBackend() = default;
    [[nodiscard]] virtual PaintResult paint(PbrMaterialDocument &,
                                            const PaintStroke &) = 0;
    virtual void context_lost() noexcept = 0;
};

} // namespace dcc
