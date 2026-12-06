#include "dcc/preview_io.hpp"
#include "dcc/texture_paint.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

namespace {
using Index = std::uint32_t;
using Edge = std::pair<Index, Index>;
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
struct Fixture {
    std::vector<dcc::SeamVertex> vertices;
    std::vector<Index> indices;
    std::vector<std::array<dcc::Vec3, 2>> seams;
};
Fixture cylinder() {
    Fixture mesh;
    constexpr Index sides = 16, rows = 5;
    for (Index y = 0; y <= rows; ++y)
        for (Index i = 0; i < sides; ++i) {
            const float angle = static_cast<float>(i) * 6.2831853F / sides;
            mesh.vertices.push_back(
                {{std::cos(angle), static_cast<float>(y) / rows * 3.F,
                  std::sin(angle)},
                 0,
                 0});
        }
    for (Index y = 0; y < rows; ++y) {
        mesh.seams.push_back({mesh.vertices[y * sides].position,
                              mesh.vertices[(y + 1) * sides].position});
        for (Index i = 0; i < sides; ++i) {
            const auto a = y * sides + i, b = y * sides + (i + 1) % sides,
                       c = a + sides, d = b + sides;
            mesh.indices.insert(mesh.indices.end(), {a, c, b, c, d, b});
        }
    }
    return mesh;
}
bool marked(const Fixture &mesh, Edge e) {
    const auto a = mesh.vertices[e.first].position;
    const auto b = mesh.vertices[e.second].position;
    for (const auto &cut : mesh.seams)
        if ((a == cut[0] && b == cut[1]) || (b == cut[0] && a == cut[1]))
            return true;
    return false;
}
void check_topology(const Fixture &mesh, const dcc::ChartUnwrap &out) {
    check(out.indices.size() == mesh.indices.size(), "triangle count changed");
    std::map<Edge, std::vector<std::array<float, 4>>> uv_edges;
    for (std::size_t t = 0; t < out.indices.size(); t += 3) {
        const auto &a = out.vertices[out.indices[t]];
        const auto &b = out.vertices[out.indices[t + 1]];
        const auto &c = out.vertices[out.indices[t + 2]];
        check((b.u - a.u) * (c.v - a.v) - (b.v - a.v) * (c.u - a.u) > 0,
              "strict output folds or collapses a face");
        for (std::size_t k = 0; k < 3; ++k) {
            const auto i = out.indices[t + k],
                       j = out.indices[t + (k + 1) % 3];
            const auto source = out.source[i], target = out.source[j];
            check(source == mesh.indices[t + k], "source order changed");
            check(out.vertices[i].position == mesh.vertices[source].position,
                  "geometry changed");
            check(out.vertices[i].u >= 0 && out.vertices[i].u <= 1 &&
                      out.vertices[i].v >= 0 && out.vertices[i].v <= 1,
                  "UV outside atlas");
            const auto &p = out.vertices[source < target ? i : j];
            const auto &q = out.vertices[source < target ? j : i];
            uv_edges[{std::min(source, target), std::max(source, target)}]
                .push_back({p.u, p.v, q.u, q.v});
        }
    }
    for (const auto &[e, sides] : uv_edges) {
        if (sides.size() != 2)
            continue;
        check((sides[0] != sides[1]) == marked(mesh, e),
              "marked seam was ignored or an automatic cut was added");
    }
}
void slit_opens_connected_cylinder() {
    const auto mesh = cylinder();
    const auto result =
        dcc::unwrap_seams_strict(mesh.vertices, mesh.indices, mesh.seams, 512);
    check(result.charts == 1, "slit cylinder must remain one unfolded patch");
    check_topology(mesh, result);
    const auto again =
        dcc::unwrap_seams_strict(mesh.vertices, mesh.indices, mesh.seams, 512);
    check(again.indices == result.indices && again.source == result.source,
          "strict topology is not deterministic");
    for (std::size_t i = 0; i < result.vertices.size(); ++i)
        check(result.vertices[i].u == again.vertices[i].u &&
                  result.vertices[i].v == again.vertices[i].v,
              "strict coordinates are not deterministic");
}
void plane_and_separated_charts() {
    Fixture mesh{{{{0, 0, 0}, 0, 0},
                  {{1, 0, 0}, 0, 0},
                  {{1, 1, 0}, 0, 0},
                  {{0, 1, 0}, 0, 0}},
                 {0, 1, 2, 0, 2, 3},
                 {}};
    auto result = dcc::unwrap_seams_strict(mesh.vertices, mesh.indices);
    check(result.charts == 1, "open plane should need no seams");
    check_topology(mesh, result);
    mesh.seams.push_back(
        {mesh.vertices[0].position, mesh.vertices[2].position});
    result = dcc::unwrap_seams_strict(mesh.vertices, mesh.indices, mesh.seams);
    check(result.charts == 2, "diagonal seam must separate both triangles");
    check_topology(mesh, result);
}
void imported_split_corners_keep_their_sources() {
    Fixture mesh{{{{0, 0, 0}, 0, 0},
                  {{1, 0, 0}, 0, 0},
                  {{1, 1, 0}, 0, 0},
                  {{0, 0, 0}, 0, 0},
                  {{1, 1, 0}, 0, 0},
                  {{0, 1, 0}, 0, 0}},
                 {0, 1, 2, 3, 4, 5},
                 {}};
    const auto result = dcc::unwrap_seams_strict(mesh.vertices, mesh.indices);
    check(result.charts == 1, "imported split normals created automatic cuts");
    check_topology(mesh, result);
    check(result.vertices.size() == 6, "original shading corners were merged");
    const auto &a = result.vertices[result.indices[0]];
    const auto &b = result.vertices[result.indices[3]];
    check(a.u == b.u && a.v == b.v, "unmarked imported boundary was cut");
}

void rejects_insufficient_seams_and_bad_meshes() {
    auto mesh = cylinder();
    const auto reject = [](const Fixture &bad) {
        bool rejected = false;
        try {
            (void)dcc::unwrap_seams_strict(bad.vertices, bad.indices,
                                           bad.seams);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        check(rejected, "strict unwrap accepted invalid input");
    };
    mesh.seams.clear();
    reject(mesh); // Annulus: needs the longitudinal cut.
    mesh = cylinder();
    mesh.indices.push_back(0);
    reject(mesh);
    mesh = cylinder();
    mesh.indices[0] = 100000;
    reject(mesh);
    mesh = cylinder();
    mesh.indices.insert(mesh.indices.end(), {0, 16, 1});
    reject(mesh); // Three faces share an edge.
    mesh = cylinder();
    const auto cancelled = dcc::unwrap_seams_strict(
        mesh.vertices, mesh.indices, mesh.seams, 512,
        [](float progress) { return progress < 0.1F; });
    check(cancelled.charts == 0, "cancelled strict unwrap returned geometry");
}
// A remesh stacks vertices: two indices at one position, joined by a
// zero-area triangle. The unwrap leaves that triangle out of the flattening
// and gives it its corners' UVs.
void stacked_vertices_ride_along() {
    Fixture mesh{{{{0, 0, 0}, 0, 0},
                  {{1, 0, 0}, 0, 0},
                  {{1, 1, 0}, 0, 0},
                  {{0, 1, 0}, 0, 0},
                  {{1, 1, 0}, 0, 0}}, // 4 sits on 2
                 {0, 1, 2, 0, 4, 3, 0, 2, 4},
                 {}};
    const auto result = dcc::unwrap_seams_strict(mesh.vertices, mesh.indices);
    check(result.indices.size() == mesh.indices.size(), "a triangle was lost");
    check(result.charts == 1, "the stack split the patch");
    for (std::size_t t = 0; t < result.indices.size(); t += 3) {
        const auto &a = result.vertices[result.indices[t]];
        const auto &b = result.vertices[result.indices[t + 1]];
        const auto &c = result.vertices[result.indices[t + 2]];
        const float area =
            (b.u - a.u) * (c.v - a.v) - (b.v - a.v) * (c.u - a.u);
        check(t == 6 ? std::abs(area) < 1e-6F : area > 0,
              t == 6 ? "the zero-area triangle has area in UV"
                     : "a real triangle folded");
    }
    // Exactly on a line, corners apart: the same.
    mesh.vertices[4].position = {0.5F, 0.5F, 0.F};
    mesh.indices = {0, 1, 2, 0, 2, 3, 0, 4, 2};
    check(
        dcc::unwrap_seams_strict(mesh.vertices, mesh.indices).indices.size() ==
            9,
        "a collinear triangle stopped the unwrap");
}
// Welding is relative to the mesh: a small sculpt's real vertices, closer
// than the old fixed 1e-4, stay apart.
void small_meshes_keep_their_vertices() {
    auto mesh = cylinder();
    for (auto &v : mesh.vertices)
        v.position = {v.position.x * 1e-5F, v.position.y * 1e-5F,
                      v.position.z * 1e-5F};
    for (auto &s : mesh.seams)
        for (auto &p : s)
            p = {p.x * 1e-5F, p.y * 1e-5F, p.z * 1e-5F};
    const auto result =
        dcc::unwrap_seams_strict(mesh.vertices, mesh.indices, mesh.seams, 512);
    check(result.charts == 1, "a tiny cylinder did not unwrap as one patch");
    check_topology(mesh, result);
}
// Two sheets crossing along one edge (surface nets makes these where two
// surfaces meet in a voxel): the four triangles pair up into two-sided
// edges instead of the mesh being refused.
void touching_sheets_pair_up() {
    Fixture mesh{{{{0, 0, 0}, 0, 0},
                  {{1, 0, 0}, 0, 0},
                  {{0.5F, 1, 0}, 0, 0},
                  {{0.5F, -1, 0}, 0, 0},
                  {{0.5F, 0, 1}, 0, 0},
                  {{0.5F, 0, -1}, 0, 0}},
                 {0, 1, 2, 1, 0, 3, 0, 1, 4, 1, 0, 5},
                 {}};
    const auto result = dcc::unwrap_seams_strict(mesh.vertices, mesh.indices);
    check(result.indices.size() == mesh.indices.size(), "a triangle was lost");
    check(result.charts == 2, "the four triangles did not pair into two");
    check_topology(mesh, result);
}
} // namespace
int main(int argc, char **argv) try {
    slit_opens_connected_cylinder();
    plane_and_separated_charts();
    imported_split_corners_keep_their_sources();
    rejects_insufficient_seams_and_bad_meshes();
    stacked_vertices_ride_along();
    small_meshes_keep_their_vertices();
    touching_sheets_pair_up();
    if (argc > 1) {
        const auto mesh = cylinder();
        auto scene = dcc::make_cube_preview();
        scene.vertices.clear();
        scene.indices = mesh.indices;
        for (const auto &v : mesh.vertices)
            scene.vertices.push_back(
                {v.position, {v.position.x, 0.F, v.position.z}, 0.F, 0.F});
        scene.draws[0].index_count = static_cast<Index>(scene.indices.size());
        scene.objects[0].name = "Seamed Cylinder";
        for (const auto &cut : mesh.seams)
            scene.seams.push_back({cut[0], cut[1]});
        dcc::save_preview_scene(argv[1], scene);
    }
    std::cout << "strict UV unwrap passed\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
