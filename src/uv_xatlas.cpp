// The xatlas unwrap: dcc::unwrap_xatlas over the vendored library. xatlas
// itself is built on its own (formwright_xatlas in CMakeLists.txt),
// single-threaded and without the project warning set.
#include "dcc/detail/weld.hpp"
#include "dcc/texture_paint.hpp"

#include "xatlas.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dcc {
namespace {

using WeldedEdge = std::pair<std::uint32_t, std::uint32_t>;
struct WeldedEdgeHash {
    std::size_t operator()(const WeldedEdge &e) const noexcept {
        return static_cast<std::size_t>(
            (static_cast<std::uint64_t>(e.first) << 32) ^ e.second);
    }
};
WeldedEdge welded_edge(std::uint32_t a, std::uint32_t b) {
    return {std::min(a, b), std::max(a, b)};
}

void check_triangles(std::span<const SeamVertex> vertices,
                     std::span<const std::uint32_t> indices) {
    if (indices.size() % 3 != 0)
        throw std::invalid_argument("unwrap_xatlas needs whole triangles");
    for (const auto index : indices)
        if (index >= vertices.size())
            throw std::invalid_argument("unwrap_xatlas index out of range");
}

// The welded id of every vertex, and of both ends of every cut after them:
// a cut names positions, and welding them with the mesh is what says which
// vertices they are.
struct Welded {
    std::vector<std::uint32_t> vertex;
    std::unordered_set<WeldedEdge, WeldedEdgeHash> cuts;
};
Welded weld_with_cuts(std::span<const SeamVertex> vertices,
                      std::span<const std::array<Vec3, 2>> cuts) {
    std::vector<Vec3> points;
    points.reserve(vertices.size() + cuts.size() * 2);
    for (const auto &vertex : vertices)
        points.push_back(vertex.position);
    for (const auto &cut : cuts) {
        points.push_back(cut[0]);
        points.push_back(cut[1]);
    }
    const auto weld = detail::weld_points(points, 1e-4F);
    Welded out;
    out.vertex.assign(weld.begin(), weld.begin() + static_cast<std::ptrdiff_t>(
                                                       vertices.size()));
    for (std::size_t c = 0; c < cuts.size(); ++c) {
        const auto a = weld[vertices.size() + c * 2];
        const auto b = weld[vertices.size() + c * 2 + 1];
        // An end that welded to no mesh vertex is a cut on another surface.
        if (a != b && a < vertices.size() && b < vertices.size())
            out.cuts.insert(welded_edge(a, b));
    }
    return out;
}

// Regions of the surface the cuts close off: triangles join across every
// welded edge exactly two of them share that is not cut. Region ids follow
// the lowest triangle in each, so they depend on the mesh alone.
std::vector<std::uint32_t> cut_regions(std::span<const std::uint32_t> indices,
                                       const Welded &welded) {
    const std::size_t triangles = indices.size() / 3;
    const auto end = [&](std::size_t t, std::size_t k) {
        return welded.vertex[indices[t * 3 + k % 3]];
    };
    // [0] and [1] the first two users, [2] how many there are.
    std::unordered_map<WeldedEdge, std::array<std::uint32_t, 3>,
                       WeldedEdgeHash>
        users;
    users.reserve(indices.size());
    for (std::size_t t = 0; t < triangles; ++t)
        for (std::size_t k = 0; k < 3; ++k) {
            if (end(t, k) == end(t, k + 1))
                continue;
            auto &slot = users[welded_edge(end(t, k), end(t, k + 1))];
            if (slot[2] < 2)
                slot[slot[2]] = static_cast<std::uint32_t>(t);
            ++slot[2];
        }
    constexpr auto kNone = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> region(triangles, kNone);
    std::vector<std::uint32_t> pending;
    std::uint32_t next = 0;
    for (std::size_t seed = 0; seed < triangles; ++seed) {
        if (region[seed] != kNone)
            continue;
        region[seed] = next;
        pending.assign(1, static_cast<std::uint32_t>(seed));
        while (!pending.empty()) {
            const auto t = pending.back();
            pending.pop_back();
            for (std::size_t k = 0; k < 3; ++k) {
                const auto key = welded_edge(end(t, k), end(t, k + 1));
                const auto found = users.find(key);
                if (key.first == key.second || found == users.end() ||
                    found->second[2] != 2 || welded.cuts.contains(key))
                    continue;
                const auto &pair = found->second;
                const auto other = pair[0] == t ? pair[1] : pair[0];
                if (region[other] != kNone)
                    continue;
                region[other] = next;
                pending.push_back(other);
            }
        }
        ++next;
    }
    return region;
}

struct AtlasDeleter {
    void operator()(xatlas::Atlas *atlas) const { xatlas::Destroy(atlas); }
};
using AtlasPtr = std::unique_ptr<xatlas::Atlas, AtlasDeleter>;

// A corner xatlas never placed -- left out of every chart, or a degenerate
// face's corner inside one, whose texture coordinate it never set, or a
// zero-area triangle its packer dropped -- sits at the atlas origin, drawing
// a sliver across the whole atlas over other charts. Packing puts every
// placed vertex at least half a texel in, so exactly (0, 0) is such a
// corner. It takes a placed corner of its own triangle instead, as its own
// copy: the triangle keeps no UV area, where it is. `out` is `mesh`
// converted, vertex for vertex; with `assign_charts` a repaired triangle
// also takes its donor's chart (xatlas left it in none).
void repair_unplaced(ChartUnwrap &out, const xatlas::Mesh &mesh,
                     bool assign_charts) {
    const auto placed = [&](std::uint32_t v) {
        if (v >= mesh.vertexCount)
            return true; // a copy made here
        const auto &x = mesh.vertexArray[v];
        return x.chartIndex >= 0 && (x.uv[0] != 0.F || x.uv[1] != 0.F);
    };
    for (std::size_t t = 0; t * 3 + 2 < out.indices.size(); ++t) {
        std::uint32_t donor = UINT32_MAX;
        for (std::size_t k = 0; k < 3 && donor == UINT32_MAX; ++k)
            if (placed(out.indices[t * 3 + k]))
                donor = out.indices[t * 3 + k];
        if (donor == UINT32_MAX)
            continue; // in no chart at all: a point at the origin
        for (std::size_t k = 0; k < 3; ++k) {
            const auto v = out.indices[t * 3 + k];
            if (placed(v))
                continue;
            auto copy = out.vertices[v];
            copy.u = out.vertices[donor].u;
            copy.v = out.vertices[donor].v;
            out.indices[t * 3 + k] =
                static_cast<std::uint32_t>(out.vertices.size());
            out.vertices.push_back(copy);
            out.source.push_back(out.source[v]);
        }
        if (assign_charts && donor < mesh.vertexCount)
            out.triangle_charts[t] =
                static_cast<std::uint32_t>(mesh.vertexArray[donor].chartIndex);
    }
}

// A triangle xatlas placed no corner of -- a chart it dropped as
// degenerate, one sliver far under a texel -- takes, corner for corner, the
// UV of a placed vertex copying the same input vertex: it shrinks to a point
// on the chart beside it and joins that chart; a whole piece dropped goes
// to a point on the first placed chart. False only when nothing was placed.
// Charts left empty are numbered out. `out` is `mesh` converted, vertex for
// vertex.
bool pin_dropped_charts(ChartUnwrap &out, const xatlas::Mesh &mesh) {
    const auto placed = [&](std::uint32_t v) {
        if (v >= mesh.vertexCount)
            return true; // a copy repair_unplaced made from a placed one
        const auto &x = mesh.vertexArray[v];
        return x.chartIndex >= 0 && (x.uv[0] != 0.F || x.uv[1] != 0.F);
    };
    const auto triangles = out.indices.size() / 3;
    // Input vertex -> a placed output vertex and its triangle's chart.
    std::unordered_map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>>
        donor;
    std::vector<std::size_t> dropped;
    std::pair<std::uint32_t, std::uint32_t> first{UINT32_MAX, 0};
    for (std::size_t t = 0; t < triangles; ++t) {
        bool any = false;
        for (std::size_t k = 0; k < 3; ++k) {
            const auto v = out.indices[t * 3 + k];
            if (placed(v)) {
                any = true;
                donor.try_emplace(out.source[v], v, out.triangle_charts[t]);
                if (first.first == UINT32_MAX)
                    first = {v, out.triangle_charts[t]};
            }
        }
        if (!any)
            dropped.push_back(t);
    }
    if (dropped.empty())
        return true;
    // Pinned slivers serve as neighbours in turn, so a run of them that
    // touches the placed surface only at one end is pinned along its length.
    // A whole piece dropped -- a speck of surface, such as a floating crumb
    // decimated to a tetrahedron -- touches nothing placed: it goes to a
    // point on the first placed chart, where it takes no texels.
    if (first.first == UINT32_MAX)
        return false;
    bool anywhere = false;
    while (!dropped.empty()) {
        std::vector<std::size_t> left;
        for (const auto t : dropped) {
            std::pair<std::uint32_t, std::uint32_t> from{UINT32_MAX, 0};
            for (std::size_t k = 0; k < 3 && from.first == UINT32_MAX; ++k)
                if (const auto it =
                        donor.find(out.source[out.indices[t * 3 + k]]);
                    it != donor.end())
                    from = it->second;
            if (from.first == UINT32_MAX && anywhere) {
                from = first;
                anywhere = false; // the rest of the piece follows it
            }
            if (from.first == UINT32_MAX) {
                left.push_back(t);
                continue;
            }
            for (std::size_t k = 0; k < 3; ++k) {
                const auto v = out.indices[t * 3 + k];
                auto copy = out.vertices[v];
                copy.u = out.vertices[from.first].u;
                copy.v = out.vertices[from.first].v;
                const auto source = out.source[v];
                const auto made =
                    static_cast<std::uint32_t>(out.vertices.size());
                out.indices[t * 3 + k] = made;
                out.vertices.push_back(copy);
                out.source.push_back(source);
                donor.try_emplace(source, made, from.second);
            }
            out.triangle_charts[t] = from.second;
        }
        anywhere = left.size() == dropped.size();
        dropped = std::move(left);
    }
    // Close the gaps the emptied charts left, keeping the others' order.
    std::vector<std::uint32_t> renumber(out.charts, 0);
    for (const auto c : out.triangle_charts)
        renumber[c] = 1;
    std::uint32_t next = 0;
    for (auto &r : renumber) {
        const auto used = r;
        r = next;
        next += used;
    }
    for (auto &c : out.triangle_charts)
        c = renumber[c];
    out.charts = next;
    return true;
}

// xatlas's output mesh as a ChartUnwrap, with UVs in the unit square. The
// atlas comes out near `resolution` but not exactly square, so both axes are
// divided by its longer side: dividing each by its own would stretch every
// chart by the aspect ratio.
ChartUnwrap to_chart_unwrap(const xatlas::Atlas &atlas,
                            std::span<const SeamVertex> vertices,
                            std::size_t triangles) {
    ChartUnwrap out;
    const auto &mesh = atlas.meshes[0];
    const float side =
        static_cast<float>(std::max({atlas.width, atlas.height, 1U}));
    out.vertices.reserve(mesh.vertexCount);
    out.source.reserve(mesh.vertexCount);
    for (std::uint32_t i = 0; i < mesh.vertexCount; ++i) {
        const auto &vertex = mesh.vertexArray[i];
        SeamVertex copy{vertices[vertex.xref].position, 0.F, 0.F};
        if (vertex.chartIndex >= 0) {
            copy.u = vertex.uv[0] / side;
            copy.v = vertex.uv[1] / side;
        }
        out.vertices.push_back(copy);
        out.source.push_back(vertex.xref);
    }
    out.indices.assign(mesh.indexArray, mesh.indexArray + mesh.indexCount);
    out.triangle_charts.assign(triangles, 0);
    for (std::uint32_t c = 0; c < mesh.chartCount; ++c) {
        const auto &chart = mesh.chartArray[c];
        for (std::uint32_t f = 0; f < chart.faceCount; ++f)
            out.triangle_charts[chart.faceArray[f]] = c;
    }
    out.charts = mesh.chartCount;
    repair_unplaced(out, mesh, true);
    return out;
}

} // namespace

ChartUnwrap unwrap_xatlas(std::span<const SeamVertex> vertices,
                          std::span<const std::uint32_t> indices,
                          std::span<const std::array<Vec3, 2>> cuts,
                          std::uint32_t resolution,
                          const std::function<bool(float)> &progress,
                          const XatlasOptions &options) {
    check_triangles(vertices, indices);
    const std::size_t triangles = indices.size() / 3;
    if (triangles == 0)
        return {};
    const auto welded = weld_with_cuts(vertices, cuts);
    const auto regions = cut_regions(indices, welded);
    std::vector<float> positions;
    positions.reserve(vertices.size() * 3);
    for (const auto &vertex : vertices) {
        positions.push_back(vertex.position.x);
        positions.push_back(vertex.position.y);
        positions.push_back(vertex.position.z);
    }

    AtlasPtr atlas{xatlas::Create()};
    xatlas::MeshDecl decl;
    decl.vertexPositionData = positions.data();
    decl.vertexPositionStride = sizeof(float) * 3;
    decl.vertexCount = static_cast<std::uint32_t>(vertices.size());
    decl.indexData = indices.data();
    decl.indexCount = static_cast<std::uint32_t>(indices.size());
    decl.indexFormat = xatlas::IndexFormat::UInt32;
    // Materials keep charts inside one region; one region needs none.
    if (std::ranges::any_of(regions, [](auto r) { return r != 0; }))
        decl.faceMaterialData = regions.data();
    // The same tolerance unwrap_charts welds with, so a mesh split for
    // normals or UVs is unwrapped as one surface by both.
    decl.epsilon = 1e-4F;
    if (xatlas::AddMesh(atlas.get(), decl) != xatlas::AddMeshError::Success)
        return {};

    // xatlas reports each phase from 0 to 100; charts are most of the
    // time, so they take most of the fraction.
    struct Report {
        const std::function<bool(float)> *progress;
        bool cancelled = false;
        float done = 0.F; // never reported backwards across phases
    } report{&progress};
    if (progress)
        xatlas::SetProgressCallback(
            atlas.get(),
            [](xatlas::ProgressCategory category, int percent, void *user) {
                auto &to = *static_cast<Report *>(user);
                float start = 0.F, span = 0.05F;
                if (category == xatlas::ProgressCategory::ComputeCharts) {
                    start = 0.05F;
                    span = 0.85F;
                } else if (category == xatlas::ProgressCategory::PackCharts) {
                    start = 0.9F;
                    span = 0.08F;
                } else if (category ==
                           xatlas::ProgressCategory::BuildOutputMeshes) {
                    start = 0.98F;
                    span = 0.02F;
                }
                to.done = std::max(to.done,
                                   start + span * static_cast<float>(percent) /
                                               100.F);
                to.cancelled = to.cancelled || !(*to.progress)(to.done);
                return !to.cancelled;
            },
            &report);
    xatlas::ChartOptions charts;
    charts.fixWinding = true;
    charts.maxCost = options.max_cost;
    charts.normalDeviationWeight = options.normal_deviation_weight;
    charts.roundnessWeight = options.roundness_weight;
    charts.straightnessWeight = options.straightness_weight;
    charts.maxIterations = std::max(options.max_iterations, 1U);
    xatlas::PackOptions pack;
    pack.resolution = std::max(resolution, 64U);
    pack.padding = options.padding;
    pack.bruteForce = options.brute_force;
    // Upstream xatlas "rotated" a chart a quarter turn by swapping u and v,
    // a mirror that would read a texture backwards on that chart; the
    // vendored copy is patched to turn it. Its turn onto the hull's axis was
    // always a true rotation.
    pack.rotateCharts = options.rotate;
    // In two steps, so a cancelled charting is never packed.
    xatlas::ComputeCharts(atlas.get(), charts);
    if (report.cancelled)
        return {};
    xatlas::PackCharts(atlas.get(), pack);
    if (report.cancelled || atlas->meshCount != 1 || atlas->atlasCount > 1)
        return {};
    return to_chart_unwrap(*atlas, vertices, triangles);
}

ChartUnwrap pack_chart_unwrap(const ChartUnwrap &unwrap,
                              std::uint32_t resolution,
                              const XatlasOptions &options) {
    if (unwrap.indices.empty())
        return {};
    // The packer works to fixed tolerances: bring the charts to a common
    // scale where their total area is about one. Relative sizes are all
    // packing keeps.
    double area = 0;
    for (std::size_t t = 0; t + 2 < unwrap.indices.size(); t += 3) {
        const auto &a = unwrap.vertices[unwrap.indices[t]];
        const auto &b = unwrap.vertices[unwrap.indices[t + 1]];
        const auto &c = unwrap.vertices[unwrap.indices[t + 2]];
        area += std::abs((static_cast<double>(b.u) - a.u) * (c.v - a.v) -
                         (static_cast<double>(b.v) - a.v) * (c.u - a.u));
    }
    const double unit = area > 0 ? 1.0 / std::sqrt(area * 0.5) : 1.0;
    std::vector<std::array<float, 2>> uvs;
    uvs.reserve(unwrap.vertices.size());
    for (const auto &v : unwrap.vertices)
        uvs.push_back(
            {static_cast<float>(v.u * unit), static_cast<float>(v.v * unit)});
    AtlasPtr atlas{xatlas::Create()};
    xatlas::UvMeshDecl decl;
    decl.vertexUvData = uvs.data();
    decl.vertexCount = static_cast<std::uint32_t>(uvs.size());
    decl.vertexStride = sizeof(uvs[0]);
    decl.indexData = unwrap.indices.data();
    decl.indexCount = static_cast<std::uint32_t>(unwrap.indices.size());
    decl.indexFormat = xatlas::IndexFormat::UInt32;
    // A chart per triangle_charts entry, even where two touch in UV.
    decl.faceMaterialData = unwrap.triangle_charts.data();
    if (xatlas::AddUvMesh(atlas.get(), decl) != xatlas::AddMeshError::Success)
        return {};
    xatlas::ComputeCharts(atlas.get()); // UV connectivity only
    xatlas::PackOptions pack;
    pack.resolution = std::max(resolution, 64U);
    pack.padding = options.padding;
    pack.bruteForce = options.brute_force;
    pack.rotateCharts = options.rotate;
    xatlas::PackCharts(atlas.get(), pack);
    // xatlas may see a chart as more than one piece where its UVs touch only
    // at a point; the charts named are kept either way. It may also see
    // fewer: it drops a chart of one sliver triangle (under a texel) as
    // degenerate. Those are pinned to a neighbour below.
    if (atlas->meshCount != 1 || atlas->atlasCount != 1)
        return {};
    const auto &mesh = atlas->meshes[0];
    const float side =
        static_cast<float>(std::max(atlas->width, atlas->height));
    ChartUnwrap packed;
    packed.charts = unwrap.charts;
    packed.triangle_charts = unwrap.triangle_charts;
    for (std::uint32_t i = 0; i < mesh.vertexCount; ++i) {
        const auto &v = mesh.vertexArray[i];
        auto copy = unwrap.vertices[v.xref];
        copy.u = v.uv[0] / side;
        copy.v = v.uv[1] / side;
        packed.vertices.push_back(copy);
        packed.source.push_back(unwrap.source[v.xref]);
    }
    packed.indices.assign(mesh.indexArray, mesh.indexArray + mesh.indexCount);
    repair_unplaced(packed, mesh, false);
    if (!pin_dropped_charts(packed, mesh))
        return {};
    return packed;
}

} // namespace dcc
