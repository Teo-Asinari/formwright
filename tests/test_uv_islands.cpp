// Islands as things you can pick up: what a click selects, what a move, turn
// or scale does to the atlas, and what the atlas view costs to build.
#include "dcc/primitives.hpp"
#include "dcc/surface_sculpt.hpp"
#include "dcc/texture_paint.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

namespace {
void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

struct Unwrapped {
    std::vector<dcc::SeamVertex> vertices;
    std::vector<std::uint32_t> indices;
    dcc::UvIslandLayout layout;
};

Unwrapped unwrap(const dcc::Mesh &mesh) {
    std::vector<dcc::SeamVertex> source;
    source.reserve(mesh.vertices.size());
    for (const auto &vertex : mesh.vertices)
        source.push_back({vertex.position, 0.F, 0.F});
    auto charted = dcc::unwrap_charts(source, mesh.indices);
    Unwrapped out;
    out.vertices = std::move(charted.vertices);
    out.indices = std::move(charted.indices);
    out.layout = dcc::build_uv_island_layout(out.vertices, out.indices);
    return out;
}

Unwrapped unwrap_cube() {
    const auto cube = dcc::build_primitive(
        dcc::PrimitiveKind::cube,
        dcc::primitive_defaults(dcc::PrimitiveKind::cube));
    dcc::Mesh mesh;
    mesh.vertices.reserve(cube.vertices.size());
    for (const auto &vertex : cube.vertices)
        mesh.vertices.push_back({vertex.position, vertex.normal});
    mesh.indices = cube.indices;
    return unwrap(mesh);
}

double island_area(const Unwrapped &mesh, std::uint32_t island) {
    double total = 0.0;
    for (std::size_t t = 0; t < mesh.layout.triangle_islands.size(); ++t) {
        if (mesh.layout.triangle_islands[t] != island)
            continue;
        const auto &a = mesh.vertices[mesh.indices[t * 3]];
        const auto &b = mesh.vertices[mesh.indices[t * 3 + 1]];
        const auto &c = mesh.vertices[mesh.indices[t * 3 + 2]];
        total +=
            0.5 * std::abs(static_cast<double>((b.u - a.u) * (c.v - a.v) -
                                               (b.v - a.v) * (c.u - a.u)));
    }
    return total;
}

// Which vertices this island's triangles use, so the test can say what must
// move and what must not.
std::vector<char> island_vertices(const Unwrapped &mesh,
                                  std::uint32_t island) {
    std::vector<char> used(mesh.vertices.size(), 0);
    for (std::size_t t = 0; t < mesh.layout.triangle_islands.size(); ++t) {
        if (mesh.layout.triangle_islands[t] != island)
            continue;
        for (std::size_t k = 0; k < 3; ++k)
            used[mesh.indices[t * 3 + k]] = 1;
    }
    return used;
}
} // namespace

int main() {
    auto cube = unwrap_cube();
    check(cube.layout.islands == 6,
          "the unwrapped cube has one island per face");

    // --- picking
    // -------------------------------------------------------------
    for (std::uint32_t island = 0; island < cube.layout.islands; ++island) {
        const auto centre = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        check(dcc::uv_island_at(cube.vertices, cube.indices,
                                cube.layout.triangle_islands, centre[0],
                                centre[1]) == island,
              "a click at an island's centre selects that island");
    }
    check(dcc::uv_island_at(cube.vertices, cube.indices,
                            cube.layout.triangle_islands, -0.5F,
                            0.5F) == std::numeric_limits<std::uint32_t>::max(),
          "a click outside the atlas selects nothing");
    {
        // Somewhere in the gutter the packing left: a click there clears,
        // rather than selecting whichever island happens to be nearest.
        bool found_empty = false;
        for (int y = 0; y < 64 && !found_empty; ++y)
            for (int x = 0; x < 64 && !found_empty; ++x) {
                const float u = (static_cast<float>(x) + 0.5F) / 64.F;
                const float v = (static_cast<float>(y) + 0.5F) / 64.F;
                found_empty =
                    dcc::uv_island_at(cube.vertices, cube.indices,
                                      cube.layout.triangle_islands, u, v) ==
                    std::numeric_limits<std::uint32_t>::max();
            }
        check(found_empty,
              "the packed atlas has empty space a click can land in");
    }

    // --- move
    // ----------------------------------------------------------------
    {
        const std::uint32_t island = 2;
        const auto before = cube.vertices;
        const auto used = island_vertices(cube, island);
        const auto centre = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        const dcc::UvIslandTransform move{0.05F, -0.02F, 0.F, 1.F};
        const auto moved = dcc::apply_uv_island_transform(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island,
            move, centre);
        check(moved > 0, "moving an island moves its vertices");
        std::size_t counted = 0;
        for (std::size_t i = 0; i < cube.vertices.size(); ++i) {
            if (used[i] != 0) {
                ++counted;
                check(std::abs((cube.vertices[i].u - before[i].u) - 0.05F) <
                              1e-6F &&
                          std::abs((cube.vertices[i].v - before[i].v) +
                                   0.02F) < 1e-6F,
                      "every vertex of the island shifts by the same offset");
            } else {
                check(std::memcmp(&cube.vertices[i], &before[i],
                                  sizeof(dcc::SeamVertex)) == 0,
                      "a move must not disturb any other island");
            }
        }
        check(counted == moved,
              "the reported count is the vertices the island uses");
        // Undo is a snapshot of exactly those vertices, so putting them back
        // restores the whole atlas bit for bit.
        for (std::size_t i = 0; i < cube.vertices.size(); ++i)
            if (used[i] != 0)
                cube.vertices[i] = before[i];
        check(std::memcmp(cube.vertices.data(), before.data(),
                          before.size() * sizeof(dcc::SeamVertex)) == 0,
              "restoring the moved vertices restores every UV bit for bit");
    }

    // --- rotate
    // --------------------------------------------------------------
    {
        const std::uint32_t island = 3;
        const auto centre = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        const auto area_before = island_area(cube, island);
        const dcc::UvIslandTransform turn{0.F, 0.F, 0.6F, 1.F};
        dcc::apply_uv_island_transform(cube.vertices, cube.indices,
                                       cube.layout.triangle_islands, island,
                                       turn, centre);
        const auto area_after = island_area(cube, island);
        check(std::abs(area_after - area_before) <= area_before * 1e-4,
              "a rotation leaves an island's UV area alone");
        const auto centre_after = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        check(std::abs(centre_after[0] - centre[0]) < 1e-5F &&
                  std::abs(centre_after[1] - centre[1]) < 1e-5F,
              "a rotation about the centre leaves the centre where it was");
    }

    // --- scale
    // ---------------------------------------------------------------
    {
        const std::uint32_t island = 4;
        const auto centre = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        const auto area_before = island_area(cube, island);
        const dcc::UvIslandTransform bigger{0.F, 0.F, 0.F, 1.5F};
        dcc::apply_uv_island_transform(cube.vertices, cube.indices,
                                       cube.layout.triangle_islands, island,
                                       bigger, centre);
        const auto area_after = island_area(cube, island);
        check(std::abs(area_after - area_before * 1.5 * 1.5) <=
                  area_before * 1e-4,
              "a scale changes UV area by the square of the factor");
        const auto centre_after = dcc::uv_island_centre(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island);
        check(std::abs(centre_after[0] - centre[0]) < 1e-5F &&
                  std::abs(centre_after[1] - centre[1]) < 1e-5F,
              "a scale about the centre leaves the centre where it was");
        // Islands may leave the unit square: that is wasted texture, not an
        // error.
        const dcc::UvIslandTransform away{2.F, 0.F, 0.F, 1.F};
        const auto pushed = dcc::apply_uv_island_transform(
            cube.vertices, cube.indices, cube.layout.triangle_islands, island,
            away, centre);
        check(pushed > 0, "an island may be dragged outside 0..1");
        check(
            dcc::uv_island_at(cube.vertices, cube.indices,
                              cube.layout.triangle_islands, 2.F,
                              centre[1]) == island,
            "an island outside the square is still pickable where it now is");
    }

    // --- what the atlas view draws ------------------------------------------
    {
        const auto sphere = unwrap(dcc::make_surface_icosphere(1.F, 3));
        std::vector<std::array<dcc::Vec3, 2>> marked;
        if (!sphere.layout.edges.empty())
            marked.push_back({sphere.layout.edges.front().p0,
                              sphere.layout.edges.front().p1});
        const auto atlas = dcc::build_uv_atlas_geometry(
            sphere.vertices, sphere.indices, sphere.layout, marked);
        std::size_t covering = 0;
        for (const auto island : sphere.layout.triangle_islands)
            if (island != std::numeric_limits<std::uint32_t>::max())
                ++covering;
        check(atlas.fill.size() == covering * 3,
              "the atlas draws every triangle that covers texels");
        check(atlas.lines.size() == sphere.layout.edges.size() * 2,
              "the atlas draws every island border as a segment");
        std::size_t marked_points = 0, seam_points = 0;
        for (const auto &point : atlas.lines) {
            if (point[2] == 2.F)
                ++marked_points;
            if (point[2] == 1.F)
                ++seam_points;
        }
        // A mark is a property of the 3D edge, and a cut edge has a border on
        // each island, so marking one marks both sides -- which is what the
        // panel has to draw, or a seam would look marked from one island and
        // not the other.
        std::size_t sides = 0;
        for (const auto &edge : sphere.layout.edges)
            if ((edge.p0 == marked.front()[0] &&
                 edge.p1 == marked.front()[1]) ||
                (edge.p0 == marked.front()[1] && edge.p1 == marked.front()[0]))
                ++sides;
        check(sides >= 1, "the marked edge is one of the layout's borders");
        check(marked_points == sides * 2,
              "a marked seam is drawn as marked on every side it has");
        check(seam_points > 0, "the unwrap's own cuts are drawn as seams");
    }

    // Two disjoint triangles deliberately occupy the same UV region. Their UV
    // edge counts are all two, but each surface has an actual open boundary;
    // the 3D adjacency fallback must retain all six borders instead of hiding
    // them.
    {
        const std::vector<dcc::SeamVertex> overlapping_open{
            {{0.F, 0.F, 0.F}, 0.F, 0.F}, {{1.F, 0.F, 0.F}, 1.F, 0.F},
            {{0.F, 1.F, 0.F}, 0.F, 1.F}, {{0.F, 0.F, 2.F}, 0.F, 0.F},
            {{1.F, 0.F, 2.F}, 1.F, 0.F}, {{0.F, 1.F, 2.F}, 0.F, 1.F}};
        const std::array<std::uint32_t, 6> overlapping_open_indices{0, 1, 2,
                                                                    3, 4, 5};
        const auto layout = dcc::build_uv_island_layout(
            overlapping_open, overlapping_open_indices);
        check(layout.edges.size() == 6,
              "overlapping UVs must retain open 3D boundaries");
        for (const auto &edge : layout.edges)
            check(!edge.seam, "overlapping open edge cannot be a seam");
    }

    // --- what it costs on a dense mesh --------------------------------------
    {
        const auto dense = unwrap(dcc::make_surface_icosphere(1.F, 6));
        const auto started = std::chrono::steady_clock::now();
        const auto atlas = dcc::build_uv_atlas_geometry(
            dense.vertices, dense.indices, dense.layout);
        const auto ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - started)
                            .count();
        std::printf("atlas geometry for %zu triangles: %zu fill vertices, %zu "
                    "line points, %.2f ms\n",
                    dense.indices.size() / 3, atlas.fill.size(),
                    atlas.lines.size(), ms);
        check(!atlas.fill.empty(), "a dense mesh still has an atlas to draw");
#if defined(FORMWRIGHT_OPTIMIZED_BUILD)
        // The panel rebuilds this only when the layout changes, so this is
        // what an unwrap costs once -- and it still fits inside one 60 Hz
        // frame.
        check(ms < 16.7, "building the atlas view must fit in a frame");
#endif
    }
    // --- a mesh with no UVs at all
    // ------------------------------------------- Exactly what a voxel sculpt
    // commits: every vertex carrying UV (0,0). The layout has nothing to
    // report, and it must not pay a quadratic weld to say so. The UV weld
    // buckets by UV cell, so coincident UVs put every point in one cell and
    // the scan of that cell's run is O(n^2).
    {
        constexpr std::size_t kTriangles = 40000;
        std::vector<dcc::SeamVertex> vertices;
        std::vector<std::uint32_t> indices;
        vertices.reserve(kTriangles * 3);
        indices.reserve(kTriangles * 3);
        for (std::size_t t = 0; t < kTriangles; ++t) {
            const auto base = static_cast<std::uint32_t>(vertices.size());
            const float x = static_cast<float>(t) * 0.01F;
            // Distinct positions, as a real sculpt has; only the UVs collapse.
            vertices.push_back({{x, 0.F, 0.F}, 0.F, 0.F});
            vertices.push_back({{x + 0.005F, 0.F, 0.F}, 0.F, 0.F});
            vertices.push_back({{x, 0.01F, 0.F}, 0.F, 0.F});
            indices.push_back(base);
            indices.push_back(base + 1);
            indices.push_back(base + 2);
        }
        const auto started = std::chrono::steady_clock::now();
        const auto layout = dcc::build_uv_island_layout(vertices, indices);
        const auto ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - started)
                            .count();
        std::printf("layout for %zu UV-less triangles: %.2f ms\n", kTriangles,
                    ms);
        check(layout.islands == 0, "a mesh with no UVs has no islands");
        check(layout.textured_triangles == 0,
              "a mesh with no UVs covers no texels");
        check(layout.edges.empty(),
              "a mesh with no UVs has no island borders");
        check(layout.triangle_islands.size() == kTriangles,
              "every triangle still gets an island slot");
        check(layout.triangle_islands.front() ==
                  std::numeric_limits<std::uint32_t>::max(),
              "a UV-degenerate triangle belongs to no island");
#if defined(FORMWRIGHT_OPTIMIZED_BUILD)
        // 40k of these took 135 s before the early-out, which is what made Tab
        // into UV Edit look like a hang on anything just out of voxel sculpt.
        check(ms < 50.0, "a mesh with no UVs must not pay a quadratic weld");
#endif
    }

    std::cout << "uv island tests passed\n";
}
