// The decimator: what it keeps (shape, borders, creases, topology), what it
// refuses (flips, pinches, folds), and that it stops where it is told.
#include "dcc/mesh_decimate.hpp"
#include "dcc/sculpt_shapes.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <map>
#include <string>
#include <utility>

namespace {
void check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

using dcc::Vec3;

dcc::Mesh voxel_shape(dcc::StampShape shape, Vec3 extent, float voxel) {
    dcc::SparseVoxelVolume volume(voxel);
    dcc::ShapeStamp s;
    s.shape = shape;
    s.center = {0, 0, 0};
    s.extent = extent;
    (void)dcc::apply_stamp(volume, s);
    return volume.extract_surface(dcc::MeshId{1}, "shape");
}

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x};
}
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(Vec3 a) { return std::sqrt(dot(a, a)); }

double signed_volume(const dcc::Mesh &m) {
    double v = 0;
    for (std::size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const auto a = m.vertices[m.indices[t]].position,
                   b = m.vertices[m.indices[t + 1]].position,
                   c = m.vertices[m.indices[t + 2]].position;
        v += static_cast<double>(dot(a, cross(b, c))) / 6.0;
    }
    return v;
}

double area(const dcc::Mesh &m) {
    double s = 0;
    for (std::size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const auto a = m.vertices[m.indices[t]].position;
        s +=
            0.5 * length(cross(sub(m.vertices[m.indices[t + 1]].position, a),
                               sub(m.vertices[m.indices[t + 2]].position, a)));
    }
    return s;
}

// Directed edge -> uses. A closed, consistently wound manifold uses each
// directed edge once and its reverse once.
std::map<std::pair<std::uint32_t, std::uint32_t>, int>
directed_edges(const dcc::Mesh &m) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
    for (std::size_t t = 0; t + 2 < m.indices.size(); t += 3)
        for (std::size_t e = 0; e < 3; ++e)
            ++uses[{m.indices[t + e], m.indices[t + (e + 1) % 3]}];
    return uses;
}

bool closed_manifold(const dcc::Mesh &m) {
    const auto uses = directed_edges(m);
    for (const auto &[edge, n] : uses) {
        if (n != 1)
            return false;
        const auto back = uses.find({edge.second, edge.first});
        if (back == uses.end() || back->second != 1)
            return false;
    }
    return true;
}

bool valid(const dcc::Mesh &m) {
    if (m.indices.size() % 3 != 0)
        return false;
    for (std::size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const auto a = m.indices[t], b = m.indices[t + 1],
                   c = m.indices[t + 2];
        if (a >= m.vertices.size() || b >= m.vertices.size() ||
            c >= m.vertices.size() || a == b || b == c || c == a)
            return false;
        const auto pa = m.vertices[a].position;
        if (!(length(cross(sub(m.vertices[b].position, pa),
                           sub(m.vertices[c].position, pa))) > 0.F))
            return false;
    }
    for (const auto &v : m.vertices)
        if (std::abs(length(v.normal) - 1.F) > 1e-3F)
            return false;
    return true;
}

// Euler characteristic V - E + F.
long euler(const dcc::Mesh &m) {
    const auto uses = directed_edges(m);
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> undirected;
    for (const auto &[e, n] : uses)
        undirected[{std::min(e.first, e.second),
                    std::max(e.first, e.second)}] += n;
    return static_cast<long>(m.vertices.size()) -
           static_cast<long>(undirected.size()) +
           static_cast<long>(m.indices.size() / 3);
}

void sphere_keeps_its_shape_and_topology() {
    const auto input =
        voxel_shape(dcc::StampShape::sphere, {0.5F, 0.5F, 0.5F}, 0.02F);
    check(closed_manifold(input), "the voxel sphere is not closed");
    double radius = 0;
    for (const auto &v : input.vertices)
        radius += length(v.position);
    radius /= static_cast<double>(input.vertices.size());

    dcc::DecimateOptions options;
    options.target_triangles = 1000;
    dcc::DecimateStats stats;
    const auto out = dcc::decimate_mesh(input, options, &stats);
    std::printf("sphere: %zu -> %zu triangles, max error %.5f\n",
                stats.triangles_in, stats.triangles_out, stats.max_error);
    check(stats.triangles_in == input.indices.size() / 3,
          "stats count the input wrong");
    check(stats.triangles_out == out.indices.size() / 3,
          "stats count the output wrong");
    check(out.indices.size() / 3 <= 1000 && out.indices.size() / 3 >= 990,
          "the sphere missed its target");
    check(valid(out), "the sphere came out with bad triangles or normals");
    check(closed_manifold(out), "the sphere came out open or non-manifold");
    check(euler(out) == 2, "the sphere's topology changed");
    for (const auto &v : out.vertices)
        check(std::abs(length(v.position) - radius) < 0.01 * radius,
              "a vertex left the sphere");
    // Outward: each normal points away from the centre.
    for (const auto &v : out.vertices)
        check(dot(v.normal, v.position) > 0.9F * length(v.position),
              "a normal points the wrong way");
    const double v0 = signed_volume(input), v1 = signed_volume(out);
    check(v1 > 0 && std::abs(v1 - v0) < 0.02 * v0, "the volume changed");
    check(!stats.stopped_by_error && !stats.cancelled, "unexpected stop");
}

void torus_keeps_its_hole() {
    const auto input =
        voxel_shape(dcc::StampShape::torus, {0.8F, 0.25F, 0.8F}, 0.025F);
    check(euler(input) == 0, "the voxel torus is not a torus");
    dcc::DecimateOptions options;
    options.target_triangles = 0;
    options.ratio = 0.F; // as far as it will go
    const auto out = dcc::decimate_mesh(input, options);
    std::printf("torus: %zu -> %zu triangles\n", input.indices.size() / 3,
                out.indices.size() / 3);
    check(valid(out), "the torus came out with bad triangles");
    check(closed_manifold(out), "the torus came out open");
    check(euler(out) == 0, "the torus's hole closed");
    check(out.indices.size() / 3 < 200, "the torus stopped far too early");
}

void box_keeps_its_corners() {
    const auto input =
        voxel_shape(dcc::StampShape::box, {0.5F, 0.3F, 0.2F}, 0.02F);
    Vec3 lo0{1e9F, 1e9F, 1e9F}, hi0{-1e9F, -1e9F, -1e9F};
    for (const auto &v : input.vertices) {
        lo0 = {std::min(lo0.x, v.position.x), std::min(lo0.y, v.position.y),
               std::min(lo0.z, v.position.z)};
        hi0 = {std::max(hi0.x, v.position.x), std::max(hi0.y, v.position.y),
               std::max(hi0.z, v.position.z)};
    }
    dcc::DecimateOptions options;
    options.target_triangles = 300;
    const auto out = dcc::decimate_mesh(input, options);
    check(valid(out) && closed_manifold(out), "the box came out broken");
    Vec3 lo{1e9F, 1e9F, 1e9F}, hi{-1e9F, -1e9F, -1e9F};
    for (const auto &v : out.vertices) {
        lo = {std::min(lo.x, v.position.x), std::min(lo.y, v.position.y),
              std::min(lo.z, v.position.z)};
        hi = {std::max(hi.x, v.position.x), std::max(hi.y, v.position.y),
              std::max(hi.z, v.position.z)};
    }
    const float tol = 0.01F;
    check(std::abs(lo.x - lo0.x) < tol && std::abs(lo.y - lo0.y) < tol &&
              std::abs(lo.z - lo0.z) < tol && std::abs(hi.x - hi0.x) < tol &&
              std::abs(hi.y - hi0.y) < tol && std::abs(hi.z - hi0.z) < tol,
          "the box lost its extent");
    check(std::abs(signed_volume(out) - signed_volume(input)) <
              0.02 * signed_volume(input),
          "the box's volume changed");
}

// An open, flat square of 40x40 quads: its border must hold, so it still
// covers the same square, flat.
dcc::Mesh grid(int n) {
    dcc::Mesh m{dcc::MeshId{1}, "grid"};
    for (int y = 0; y <= n; ++y)
        for (int x = 0; x <= n; ++x)
            m.vertices.push_back(
                {{-1.F + 2.F * static_cast<float>(x) / static_cast<float>(n),
                  -1.F + 2.F * static_cast<float>(y) / static_cast<float>(n),
                  0.F},
                 {0, 0, 1}});
    const auto at = [n](int x, int y) {
        return static_cast<std::uint32_t>(y * (n + 1) + x);
    };
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            m.indices.insert(m.indices.end(),
                             {at(x, y), at(x + 1, y), at(x + 1, y + 1)});
            m.indices.insert(m.indices.end(),
                             {at(x, y), at(x + 1, y + 1), at(x, y + 1)});
        }
    return m;
}

void open_border_holds() {
    const auto input = grid(40);
    dcc::DecimateOptions options;
    options.ratio = 0.05F;
    const auto out = dcc::decimate_mesh(input, options);
    std::printf("grid: %zu -> %zu triangles\n", input.indices.size() / 3,
                out.indices.size() / 3);
    check(valid(out), "the grid came out with bad triangles");
    check(out.indices.size() / 3 <= 160, "the grid missed its target");
    check(std::abs(area(out) - 4.0) < 1e-4, "the grid's area changed");
    for (const auto &v : out.vertices) {
        check(std::abs(v.position.z) < 1e-6F, "the grid left its plane");
        check(std::max(std::abs(v.position.x), std::abs(v.position.y)) <=
                  1.F + 1e-6F,
              "the grid grew past its border");
        check(v.normal.z > 0.999F, "a grid triangle flipped");
    }
    // Every corner of the square is still a vertex.
    for (const float x : {-1.F, 1.F})
        for (const float y : {-1.F, 1.F})
            check(std::any_of(out.vertices.begin(), out.vertices.end(),
                              [&](const dcc::Vertex &v) {
                                  return std::abs(v.position.x - x) < 1e-5F &&
                                         std::abs(v.position.y - y) < 1e-5F;
                              }),
                  "a corner of the grid moved");
}

void error_limit_stops_early() {
    const auto input =
        voxel_shape(dcc::StampShape::sphere, {0.5F, 0.5F, 0.5F}, 0.02F);
    dcc::DecimateOptions loose, tight;
    loose.ratio = tight.ratio = 0.F;
    tight.max_error = 0.002F;
    dcc::DecimateStats s_loose, s_tight;
    const auto a = dcc::decimate_mesh(input, loose, &s_loose);
    const auto b = dcc::decimate_mesh(input, tight, &s_tight);
    std::printf("error limit: %zu triangles at max error %.5f; %zu with no "
                "limit\n",
                s_tight.triangles_out, s_tight.max_error,
                s_loose.triangles_out);
    check(s_tight.stopped_by_error, "the error limit did not stop it");
    check(s_tight.max_error <= 0.002F, "a collapse passed the error limit");
    check(s_tight.triangles_out > 2 * s_loose.triangles_out,
          "the error limit made no difference");
    check(s_tight.triangles_out < s_tight.triangles_in / 4,
          "the error limit stopped it far too early");
    check(closed_manifold(a) && closed_manifold(b), "came out open");
}

void tetrahedron_does_not_fold() {
    dcc::Mesh m{dcc::MeshId{1}, "tet"};
    m.vertices = {{{1, 1, 1}, {}},
                  {{1, -1, -1}, {}},
                  {{-1, 1, -1}, {}},
                  {{-1, -1, 1}, {}}};
    m.indices = {0, 1, 2, 0, 2, 3, 0, 3, 1, 1, 3, 2};
    dcc::DecimateOptions options;
    options.ratio = 0.F;
    const auto out = dcc::decimate_mesh(m, options);
    check(out.indices.size() == 12, "the tetrahedron folded");
}

// Three triangles on one edge, and junk indices: it must not crash, and the
// shared edge holds.
void non_manifold_and_bad_input() {
    dcc::Mesh m = grid(6);
    const auto base = static_cast<std::uint32_t>(m.vertices.size());
    m.vertices.push_back({{0.F, 0.F, 1.F}, {}});
    // A fin standing on the grid's edge between its vertices 24 and 25.
    m.indices.insert(m.indices.end(), {24, 25, base});
    m.indices.insert(m.indices.end(), {0, 0, 1});      // degenerate
    m.indices.insert(m.indices.end(), {0, 1, 999999}); // out of range
    dcc::DecimateOptions options;
    options.ratio = 0.F;
    const auto out = dcc::decimate_mesh(m, options);
    check(valid(out), "bad input came out broken");
    const auto p24 = m.vertices[24].position, p25 = m.vertices[25].position;
    bool has24 = false, has25 = false;
    for (const auto &v : out.vertices) {
        has24 = has24 || v.position == p24;
        has25 = has25 || v.position == p25;
    }
    check(has24 && has25, "the non-manifold edge moved");
    (void)dcc::decimate_mesh(dcc::Mesh{dcc::MeshId{1}, "empty"});
}

void cancels_and_is_deterministic() {
    const auto input =
        voxel_shape(dcc::StampShape::sphere, {0.5F, 0.5F, 0.5F}, 0.02F);
    dcc::DecimateOptions options;
    options.target_triangles = 2000;
    float last = -1.F;
    bool rising = true;
    options.progress = [&](float done) {
        rising = rising && done >= last && done <= 1.F;
        last = done;
        return done < 0.5F;
    };
    dcc::DecimateStats stats;
    const auto cancelled = dcc::decimate_mesh(input, options, &stats);
    check(stats.cancelled && cancelled.indices.empty(),
          "cancelling did not cancel");
    check(rising && last >= 0.5F, "progress went backwards");
    options.progress = {};
    const auto a = dcc::decimate_mesh(input, options);
    const auto b = dcc::decimate_mesh(input, options);
    check(a.indices == b.indices && a.vertices == b.vertices,
          "two runs differ");
}

void speed() {
    // About half a million triangles (the volume's cell limit) to 20k, the
    // size an export unwraps.
    const auto input =
        voxel_shape(dcc::StampShape::sphere, {0.5F, 0.5F, 0.5F}, 0.0035F);
    dcc::DecimateOptions options;
    options.target_triangles = 20000;
    const auto start = std::chrono::steady_clock::now();
    const auto out = dcc::decimate_mesh(input, options);
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - start)
                          .count();
    std::printf("speed: %zu -> %zu triangles in %.0f ms\n",
                input.indices.size() / 3, out.indices.size() / 3, ms);
    check(closed_manifold(out), "the large sphere came out open");
}

} // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::string(argv[1]) == "speed") {
        try {
            speed();
        } catch (const std::exception &e) {
            std::cerr << "speed: " << e.what() << '\n';
            return 1;
        }
        return 0;
    }
    sphere_keeps_its_shape_and_topology();
    torus_keeps_its_hole();
    box_keeps_its_corners();
    open_border_holds();
    error_limit_stops_early();
    tetrahedron_does_not_fold();
    non_manifold_and_bad_input();
    cancels_and_is_deterministic();
    std::cout << "mesh decimate tests passed\n";
    return 0;
}
