#include "dcc/mesh_edit.hpp"
#include "dcc/primitives.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <tuple>

namespace {
void check(bool ok, const char *message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
dcc::EditableMesh primitive(dcc::PrimitiveKind kind) {
    const auto p = dcc::build_primitive(kind, dcc::primitive_defaults(kind));
    dcc::EditableMesh m;
    m.vertices = p.vertices;
    m.indices = p.indices;
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        m.face_draw.push_back(static_cast<std::uint32_t>(f % 2));
        m.face_source.push_back(static_cast<std::uint32_t>(f));
    }
    return m;
}
bool closed(const dcc::EditableMesh &m) {
    std::vector<dcc::Vec3> points;
    std::vector<int> remap(m.vertices.size(), -1);
    std::map<std::tuple<long long, long long, long long>, std::vector<int>>
        cells;
    std::map<std::pair<int, int>, std::pair<int, int>> edges;
    auto id = [&](std::uint32_t v) {
        if (remap[v] >= 0)
            return remap[v];
        auto p = m.vertices[v].position;
        const auto x = static_cast<long long>(std::floor(p.x * 1e6));
        const auto y = static_cast<long long>(std::floor(p.y * 1e6));
        const auto z = static_cast<long long>(std::floor(p.z * 1e6));
        for (int a = -1; a <= 1; ++a)
            for (int b = -1; b <= 1; ++b)
                for (int c = -1; c <= 1; ++c) {
                    const auto cell = cells.find({x + a, y + b, z + c});
                    if (cell == cells.end())
                        continue;
                    for (auto candidate : cell->second) {
                        auto q = points[static_cast<std::size_t>(candidate)];
                        if (std::hypot(p.x - q.x, p.y - q.y, p.z - q.z) <
                            1e-6) {
                            remap[v] = candidate;
                            return candidate;
                        }
                    }
                }
        remap[v] = static_cast<int>(points.size());
        cells[{x, y, z}].push_back(remap[v]);
        points.push_back(p);
        return remap[v];
    };
    for (std::size_t f = 0; f < m.face_count(); ++f)
        for (std::size_t c = 0; c < 3; ++c) {
            int a = id(m.indices[3 * f + c]),
                b = id(m.indices[3 * f + (c + 1) % 3]);
            if (a == b)
                return false;
            auto &e = edges[std::minmax(a, b)];
            ++e.first;
            e.second += a < b ? 1 : -1;
        }
    for (const auto &[edge, count] : edges)
        if (count.first != 2 || count.second != 0)
            return false;
    return true;
}
double volume(const dcc::EditableMesh &m) {
    double sum = 0;
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        auto a = m.vertices[m.indices[3 * f]].position;
        auto b = m.vertices[m.indices[3 * f + 1]].position;
        auto c = m.vertices[m.indices[3 * f + 2]].position;
        sum += (double(a.x) * (b.y * c.z - b.z * c.y) +
                double(a.y) * (b.z * c.x - b.x * c.z) +
                double(a.z) * (b.x * c.y - b.y * c.x)) /
               6;
    }
    return sum;
}
void verify(const dcc::EditableMesh &m, dcc::Vec3 point, dcc::Vec3 normal) {
    std::string error;
    const auto cut = dcc::split_by_plane(m, point, normal, true, &error);
    if (!cut)
        std::cerr << error << '\n';
    check(bool(cut), "closed mesh cuts successfully");
    check(closed(cut->kept) && closed(cut->moved),
          "both halves are closed with consistent edge winding");
    check(volume(cut->kept) * volume(m) > 0 &&
              volume(cut->moved) * volume(m) > 0,
          "outward cap winding");
    check(std::abs(volume(cut->kept) + volume(cut->moved) - volume(m)) < 1e-5,
          "cut conserves volume");
    for (const auto *side : {&cut->kept, &cut->moved}) {
        check(side->face_draw.size() == side->face_count(),
              "material per face");
        for (std::size_t f = 0; f < side->face_count(); ++f) {
            auto source = side->face_source[f];
            if (source == std::numeric_limits<std::uint32_t>::max())
                continue;
            check(side->face_draw[f] == m.face_draw[source],
                  "material retained");
        }
    }
}
dcc::EditableMesh dense_cylinder(std::uint32_t segments,
                                 std::uint32_t layers) {
    dcc::EditableMesh mesh;
    for (std::uint32_t y = 0; y <= layers; ++y)
        for (std::uint32_t i = 0; i < segments; ++i) {
            const double angle = 6.283185307179586 * double(i) / segments;
            const auto x = static_cast<float>(std::cos(angle));
            const auto z = static_cast<float>(std::sin(angle));
            mesh.vertices.push_back(
                {{x,
                  2.F * static_cast<float>(y) / static_cast<float>(layers) -
                      1.F,
                  z},
                 {x, 0, z},
                 0,
                 0});
        }
    const auto top = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back({{0, 1, 0}, {0, 1, 0}, 0, 0});
    const auto bottom = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back({{0, -1, 0}, {0, -1, 0}, 0, 0});
    for (std::uint32_t i = 0; i < segments; ++i) {
        const auto next = (i + 1) % segments;
        mesh.indices.insert(mesh.indices.end(),
                            {bottom, i, next, top, layers * segments + next,
                             layers * segments + i});
        for (std::uint32_t y = 0; y < layers; ++y) {
            const auto a = y * segments + i, b = y * segments + next;
            const auto c = a + segments, d = b + segments;
            mesh.indices.insert(mesh.indices.end(), {a, c, b, b, c, d});
        }
    }
    return mesh;
}
void dense_case(std::uint32_t segments, std::uint32_t layers, bool topology) {
    auto mesh = dense_cylinder(segments, layers);
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    const auto cut =
        dcc::split_by_plane(mesh, {0, 0.137F, 0}, {0, 1, 0}, true, &error);
    const auto elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
            .count();
    if (!cut)
        std::cerr << error << "\n";
    check(bool(cut), "dense near-collinear contour cuts successfully");
    const auto faces = cut->kept.face_count() + cut->moved.face_count();
    check(faces < mesh.face_count() + 20 * segments,
          "cap reconstruction has bounded triangle growth");
    check(std::abs(volume(cut->kept) + volume(cut->moved) - volume(mesh)) <
              1e-4,
          "dense cut conserves volume");
    if (topology)
        check(closed(cut->kept) && closed(cut->moved),
              "dense cut stays watertight");
    std::cout << "dense cut: " << mesh.face_count() << " input triangles, "
              << 2 * segments << " boundary points, " << faces
              << " output triangles, " << elapsed << " s\n";
}
} // namespace
int main(int argc, char **argv) {
    if (argc > 1) {
        const auto segments =
            static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
        const auto layers = argc > 2 ? static_cast<std::uint32_t>(
                                           std::strtoul(argv[2], nullptr, 10))
                                     : 4;
        check(segments >= 8 && segments <= 100000 && layers >= 1 &&
                  layers <= 256,
              "valid benchmark dimensions");
        dense_case(segments, layers, false);
        return 0;
    }
    auto cube = primitive(dcc::PrimitiveKind::cube);
    auto shifted = cube;
    for (auto &v : shifted.vertices) {
        v.position.x += 1000.F;
        v.position.y += 2000.F;
        v.position.z -= 3000.F;
    }
    for (auto n : {dcc::Vec3{1, 2, 3}, dcc::Vec3{1, -.3F, .7F},
                   dcc::Vec3{.2F, .5F, -.8F}}) {
        const auto cut = dcc::split_by_plane(shifted, {1000, 2000, -3000}, n);
        check(bool(cut), "oblique cut of an offset closed cube must cap");
        check(closed(cut->kept) && closed(cut->moved),
              "offset cube caps stay watertight");
    }
    auto small = primitive(dcc::PrimitiveKind::uv_sphere);
    for (auto &v : small.vertices) {
        v.position.x = v.position.x * .1F + 1.F;
        v.position.y = v.position.y * .1F + 2.F;
        v.position.z = v.position.z * .1F + 3.F;
    }
    const auto small_cut =
        dcc::split_by_plane(small, {1, 2, 3}, {.7F, -.4F, .6F});
    check(bool(small_cut), "small offset sphere caps on oblique plane");
    check(closed(small_cut->kept) && closed(small_cut->moved),
          "small offset sphere stays closed");
    verify(cube, {0, 0, 0}, {1, 0, 0});
    verify(cube, {0.1F, 0, 0}, {1, 2, 3});
    verify(cube, {0, 0, 0}, {1, 1, 0});    // Through existing edges.
    verify(cube, {0.5F, 0, 0}, {1, 1, 1}); // Through vertices.
    verify(primitive(dcc::PrimitiveKind::torus), {0, 0, 0}, {0, 1, 0});
    verify(primitive(dcc::PrimitiveKind::torus), {0, 0, 0}, {1, 0, 0});
    verify(primitive(dcc::PrimitiveKind::uv_sphere), {0, 0, 0}, {1, 2, 3});
    check(!dcc::split_by_plane(cube, {2, 0, 0}, {1, 0, 0}), "miss rejected");
    check(!dcc::split_by_plane(cube, {0, 0, 0}, {0, 0, 0}),
          "zero normal rejected");
    check(!dcc::split_by_plane(cube, {0, 0, 0},
                               {std::numeric_limits<float>::infinity(), 0, 0}),
          "infinity rejected");
    auto invalid = cube;
    invalid.indices[0] = 99999;
    check(!dcc::split_by_plane(invalid, {0, 0, 0}, {1, 0, 0}),
          "invalid index rejected");
    // A concave L prism, cut across its depth: a fan would fill its notch.
    dcc::EditableMesh concave;
    const std::array<std::array<float, 2>, 6> outline{
        {{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}}};
    for (float y : {-0.5F, 0.5F})
        for (auto p : outline)
            concave.vertices.push_back({{p[0], y, p[1]}, {0, 1, 0}, 0, 0});
    const std::array<std::uint32_t, 12> surface{0, 1, 3, 1, 2, 3,
                                                0, 3, 5, 3, 4, 5};
    for (std::size_t f = 0; f < surface.size(); f += 3) {
        concave.indices.insert(concave.indices.end(),
                               {surface[f], surface[f + 1], surface[f + 2],
                                surface[f] + 6, surface[f + 2] + 6,
                                surface[f + 1] + 6});
    }
    for (std::uint32_t a = 0; a < 6; ++a) {
        const auto b = (a + 1) % 6;
        concave.indices.insert(concave.indices.end(),
                               {a, a + 6, b, b, a + 6, b + 6});
    }
    for (std::size_t f = 0; f < concave.face_count(); ++f) {
        concave.face_draw.push_back(0);
        concave.face_source.push_back(static_cast<std::uint32_t>(f));
    }
    verify(concave, {0, 0, 0}, {0, 1, 0});
    // Nested shells create a cap with a hole. A separate island stays
    // separate.
    auto hollow = cube;
    const auto base = static_cast<std::uint32_t>(hollow.vertices.size());
    for (auto v : cube.vertices) {
        v.position.x *= 0.5F;
        v.position.y *= 0.5F;
        v.position.z *= 0.5F;
        hollow.vertices.push_back(v);
    }
    for (std::size_t f = 0; f < cube.face_count(); ++f) {
        hollow.indices.insert(hollow.indices.end(),
                              {base + cube.indices[3 * f],
                               base + cube.indices[3 * f + 2],
                               base + cube.indices[3 * f + 1]});
        hollow.face_draw.push_back(1);
        hollow.face_source.push_back(
            static_cast<std::uint32_t>(hollow.face_source.size()));
    }
    verify(hollow, {0, 0, 0}, {1, 0, 0});
    for (int i = 0; i < 12; ++i)
        verify(cube, {0.01F * static_cast<float>(i), 0, 0},
               {1.F, 0.17F * static_cast<float>(i) - 0.7F,
                0.31F * static_cast<float>(i) - 1.1F});
    auto sheet = primitive(dcc::PrimitiveKind::plane);
    std::string open_error;
    check(!dcc::split_by_plane(sheet, {0, 0, 0}, {1, 0, 0}, true, &open_error),
          "open caps rejected");
    check(open_error.find("open ends") != std::string::npos,
          "a genuinely open cut reports open ends");
    const auto open = dcc::split_by_plane(sheet, {0, 0, 0}, {1, 0, 0}, false);
    check(bool(open), "uncapped sheet can split");
    for (const auto *side : {&open->kept, &open->moved})
        for (const auto &v : side->vertices) {
            check(std::abs(v.u - (v.position.x * 0.5F + 0.5F)) < 1e-5,
                  "cut interpolates UV coordinates");
        }
    std::atomic<bool> stop{true};
    dcc::PlaneCutControl control{&stop, {}};
    std::string cancel_error;
    check(!dcc::split_by_plane(cube, {0, 0, 0}, {1, 0, 0}, true, &cancel_error,
                               &control),
          "pre-cancelled cut returns no mesh");
    stop = false;
    control.progress = [&](const char *, float fraction) {
        if (fraction >= 0.55F)
            stop = true;
    };
    check(!dcc::split_by_plane(cube, {0, 0, 0}, {1, 0, 0}, true, &cancel_error,
                               &control),
          "cancellation during capping returns no partial result");
    check(cancel_error.find("cancelled") != std::string::npos,
          "cancellation is reported");
    dense_case(2048, 4, true);
    dense_case(8192, 2, true);
    std::cout << "plane cut tests passed\n";
}
