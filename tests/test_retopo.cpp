#include "dcc/obj_io.hpp"
#include "dcc/primitives.hpp"
#include "dcc/retopo.hpp"
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using dcc::Vec3;
using namespace dcc::retopo;

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

float distance(Vec3 a, Vec3 b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) +
                     (a.z - b.z) * (a.z - b.z));
}

// A unit-radius icosphere as the reference.
struct Sphere {
    std::vector<Vec3> positions;
    std::vector<std::uint32_t> indices;
    Reference ref;
    Sphere() {
        const auto mesh = dcc::make_surface_icosphere(1.F, 4);
        for (const auto &v : mesh.vertices)
            positions.push_back(v.position);
        indices = mesh.indices;
        ref = Reference(positions, indices);
    }
};

void reference_queries() {
    Sphere s;
    require(s.ref.closed(), "an icosphere is closed");
    const auto near = s.ref.closest({0.F, 3.F, 0.F});
    require(std::abs(near.point.y - 1.F) < 0.02F && near.normal.y > 0.95F,
            "closest point above the sphere is its top");
    const auto hit = s.ref.raycast({0.F, 0.F, 5.F}, {0.F, 0.F, -1.F});
    require(hit && std::abs(hit->point.z - 1.F) < 0.02F &&
                hit->normal.z > 0.95F,
            "a ray down -z hits the front of the sphere");
    require(!s.ref.raycast({0.F, 5.F, 5.F}, {0.F, 0.F, -1.F}),
            "a ray past the sphere misses");
    // A cube split along its UV seams (24 corners) is still closed.
    const auto cube = dcc::build_primitive(
        dcc::PrimitiveKind::cube,
        dcc::primitive_defaults(dcc::PrimitiveKind::cube));
    std::vector<Vec3> corners;
    for (const auto &v : cube.vertices)
        corners.push_back(v.position);
    require(Reference(corners, cube.indices).closed(),
            "a seam-split cube reads as closed");
}

// Faces agree on winding across shared edges, and an edge takes at most two.
void faces_and_edges() {
    Sphere s;
    Mesh m;
    const auto a = m.add_vertex(s.ref, {-0.2F, -0.2F, 2.F});
    const auto b = m.add_vertex(s.ref, {0.2F, -0.2F, 2.F});
    const auto c = m.add_vertex(s.ref, {0.2F, 0.2F, 2.F});
    const auto d = m.add_vertex(s.ref, {-0.2F, 0.2F, 2.F});
    require(std::abs(distance(m.positions[a], {}) - 1.F) < 0.02F,
            "a new vertex lands on the reference");
    // Given clockwise from outside: turned to face out.
    const std::array<std::uint32_t, 4> quad{a, d, c, b};
    const auto f = m.add_face(s.ref, quad);
    require(f != npos, "a quad on four new vertices");
    const auto &q = m.faces[f];
    const Vec3 p0 = m.positions[q.v[0]], p1 = m.positions[q.v[1]],
               p2 = m.positions[q.v[2]];
    const Vec3 e1{p1.x - p0.x, p1.y - p0.y, p1.z - p0.z};
    const Vec3 e2{p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
    require(e1.x * e2.y - e1.y * e2.x > 0.F,
            "a lone face is turned to face out of the reference");
    require(m.add_face(s.ref, quad) == npos, "the same face twice");
    // Grow off the right edge (b, c): its winding agrees.
    const auto right =
        m.extend_edge(s.ref, b, c, {0.6F, -0.2F, 2.F}, {0.6F, 0.2F, 2.F});
    require(right != npos, "extending a boundary edge");
    std::set<std::pair<std::uint32_t, std::uint32_t>> directed;
    for (const auto &face : m.faces)
        for (std::uint8_t k = 0; k < face.n; ++k)
            require(
                directed.emplace(face.v[k], face.v[(k + 1U) % face.n]).second,
                "two faces run an edge the same way");
    // The shared edge (b, c) now has two faces: a third is refused.
    const auto e = m.add_vertex(s.ref, {0.4F, 0.F, 2.F});
    const std::array<std::uint32_t, 3> tri{b, c, e};
    require(m.add_face(s.ref, tri) == npos, "a third face on one edge");
    const auto st = m.stats();
    require(st.quads == 2 && st.triangles == 0 && st.boundary_edges == 6,
            "two quads side by side have six open edges");
    // Merging the far corners of the second quad leaves a triangle.
    const auto far = m.faces[right];
    // Its two new corners (it may have been turned on the way in).
    std::vector<std::uint32_t> fresh;
    for (std::uint8_t k = 0; k < far.n; ++k)
        if (far.v[k] != b && far.v[k] != c)
            fresh.push_back(far.v[k]);
    require(fresh.size() == 2, "an extended quad has two new corners");
    m.merge_vertices(fresh[0], fresh[1]);
    const auto merged = m.stats();
    require(
        merged.triangles == 1 && merged.quads == 1,
        "a merged quad becomes a triangle: " + std::to_string(merged.quads) +
            " quads, " + std::to_string(merged.triangles) + " triangles, " +
            std::to_string(m.faces.size()) + " faces");
}

void triangulate_round_trip() {
    Sphere s;
    AutoOptions options;
    options.target_faces = 300;
    const Mesh m = auto_retopo(s.ref, options);
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> second;
    m.triangulate(indices, second);
    require(indices.size() == m.faces.size() * 6,
            "every quad makes two triangles");
    const Mesh back = Mesh::from_triangles(m.positions, indices, second);
    require(back.stats() == m.stats(), "triangles rejoin into the same quads");
}

// The automatic start: all quads, closed, near the target count, on the
// surface.
void auto_quads() {
    Sphere s;
    for (const std::uint32_t target : {200U, 1500U}) {
        AutoOptions options;
        options.target_faces = target;
        const auto start = std::chrono::steady_clock::now();
        const Mesh m = auto_retopo(s.ref, options);
        const auto ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - start)
                            .count();
        const auto st = m.stats();
        std::cout << "auto_retopo target " << target << ": " << st.quads
                  << " quads, " << st.triangles << " tris, " << st.poles
                  << " poles, " << st.boundary_edges << " open edges, " << ms
                  << " ms\n";
        require(st.triangles == 0 && st.quads > 0, "auto retopo is all quads");
        require(st.boundary_edges == 0 && st.nonmanifold_edges == 0,
                "auto retopo of a closed surface is closed and manifold");
        require(st.quads > target * 6 / 10 && st.quads < target * 15 / 10,
                "auto retopo misses its target face count");
        float worst = 0.F;
        for (const auto &p : m.positions)
            worst = std::max(worst, std::abs(distance(p, {}) - 1.F));
        require(worst < 0.02F, "auto retopo strays off the surface");
    }
}

void relax_and_mirror() {
    Sphere s;
    Mesh m;
    const Mirror mirror{true};
    // A quad right of the plane, its left edge on it.
    const auto a = m.add_vertex(s.ref, {0.001F, -0.2F, 2.F});
    const auto b = m.add_vertex(s.ref, {0.4F, -0.2F, 2.F});
    const auto c = m.add_vertex(s.ref, {0.4F, 0.2F, 2.F});
    const auto d = m.add_vertex(s.ref, {0.001F, 0.2F, 2.F});
    m.weld_to_plane(s.ref, mirror);
    require(m.positions[a].x == 0.F, "a vertex near the plane goes on it");
    const std::array<std::uint32_t, 4> quad{a, b, c, d};
    const auto f = m.add_face(s.ref, quad);
    const auto g = m.mirror_face(s.ref, f, mirror);
    require(g != npos, "the mirrored copy of a face");
    require(m.positions.size() == 6, "plane vertices are shared, not copied");
    require(m.stats().boundary_edges == 6, "the two halves join on the plane");
    m.positions[b].y += 0.1F;
    m.relax(s.ref, {}, -1.F, 0.5F, 5, mirror);
    require(m.positions[a].x == 0.F && m.positions[d].x == 0.F,
            "relax keeps plane vertices on the plane");
    for (const auto &p : m.positions)
        require(std::abs(distance(p, {}) - 1.F) < 0.02F,
                "relax keeps vertices on the reference");
}

// A retopo saved as triangles with quad flags exports its quads to OBJ.
void obj_keeps_quads() {
    Sphere s;
    AutoOptions options;
    options.target_faces = 300;
    const Mesh m = auto_retopo(s.ref, options);
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> second;
    m.triangulate(indices, second);
    dcc::PreviewScene scene;
    for (const auto &p : m.positions) {
        dcc::PreviewVertex v;
        v.position = p;
        v.normal = p;
        scene.vertices.push_back(v);
    }
    scene.indices = indices;
    dcc::PreviewDraw draw;
    draw.index_count = static_cast<std::uint32_t>(indices.size());
    draw.quad_second = second;
    scene.draws.push_back(draw);
    dcc::PreviewObject object;
    object.name = "Sphere retopo";
    object.draw_count = 1;
    scene.objects.push_back(object);
    const std::array<int, 1> which{0};
    const std::array<std::array<float, 16>, 1> models{
        {{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 1, 0, 0, 1}}};
    const auto text = dcc::export_scene_obj(scene, which, models);
    std::istringstream lines(text);
    std::string line;
    std::size_t quads = 0, triangles = 0, vertices = 0;
    float far = 0.F;
    while (std::getline(lines, line)) {
        if (line.rfind("v ", 0) == 0) {
            ++vertices;
            float x{}, y{}, z{};
            std::istringstream(line.substr(2)) >> x >> y >> z;
            far = std::max(
                far, std::abs(distance({x, y, z}, {1.F, 0.F, 0.F}) - 2.F));
        }
        if (line.rfind("f ", 0) != 0)
            continue;
        const auto corners = static_cast<std::size_t>(
            std::count(line.begin(), line.end(), ' '));
        (corners == 4 ? quads : triangles)++;
    }
    require(text.find("o Sphere_retopo") != std::string::npos,
            "the object is named, spaces made safe");
    require(quads == m.stats().quads && triangles == 0,
            "OBJ export loses quads: " + std::to_string(quads) + " of " +
                std::to_string(m.stats().quads));
    require(vertices == m.positions.size(), "every vertex once");
    require(far < 0.05F, "positions go through the object's matrix");
    // Without flags, the same draw is all triangles.
    scene.draws[0].quad_second.clear();
    const auto plain = dcc::export_scene_obj(scene, which, models);
    std::istringstream plain_lines(plain);
    std::size_t plain_quads = 0;
    while (std::getline(plain_lines, line))
        if (line.rfind("f ", 0) == 0 &&
            std::count(line.begin(), line.end(), ' ') == 4)
            ++plain_quads;
    require(plain_quads == 0, "unflagged triangles export as triangles");
}

// Mirrored auto: closed, all quads, and every vertex has its exact twin.
void auto_mirrored() {
    for (const bool follow : {false, true}) {
        Sphere s;
        AutoOptions options;
        options.target_faces = 600;
        options.mirror.on = true;
        options.follow_forms = follow;
        const Mesh m = auto_retopo(s.ref, options);
        const auto st = m.stats();
        std::cout << (follow ? "mirrored follow: " : "mirrored auto: ")
                  << st.quads << " quads, " << st.boundary_edges
                  << " open edges, " << st.nonmanifold_edges
                  << " nonmanifold, " << st.triangles << " tris\n";
        require(st.triangles == 0 && st.boundary_edges == 0 &&
                    st.nonmanifold_edges == 0,
                "mirrored auto retopo is closed, manifold and all quads");
        require(st.quads > 360 && st.quads < 900,
                "mirrored auto retopo misses its target");
        std::set<std::array<float, 3>> points;
        std::size_t on_plane = 0;
        for (const auto &p : m.positions) {
            points.insert({p.x, p.y, p.z});
            on_plane += p.x == 0.F ? 1 : 0;
        }
        for (const auto &p : m.positions)
            require(points.contains({-p.x, p.y, p.z}),
                    "a vertex without its mirror twin");
        require(on_plane > 8, "no centre loop on the plane");
    }
}

// Follow forms: all quads, closed, near the target, on the surface; and on
// a long ellipsoid its edges run along and around the long axis (its
// principal directions) far more often than the even mesh's do.
void follow_forms() {
    Sphere s;
    AutoOptions options;
    options.target_faces = 800;
    options.follow_forms = true;
    const auto start = std::chrono::steady_clock::now();
    const Mesh m = auto_retopo(s.ref, options);
    const auto ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    const auto st = m.stats();
    std::cout << "follow forms on a sphere: " << st.quads << " quads, "
              << st.triangles << " tris, " << st.poles << " poles, "
              << st.boundary_edges << " open, " << st.nonmanifold_edges
              << " nonmanifold, " << ms << " ms\n";
    require(st.triangles == 0 && st.quads > 0, "follow forms is all quads");
    require(st.boundary_edges == 0 && st.nonmanifold_edges == 0,
            "follow forms on a closed surface is closed and manifold");
    require(st.quads > 400 && st.quads < 1400,
            "follow forms misses its target");
    for (const auto &p : m.positions)
        require(std::abs(distance(p, {}) - 1.F) < 0.03F,
                "follow forms strays off the surface");

    // The ellipsoid: the sphere stretched three times along y.
    std::vector<Vec3> stretched = s.positions;
    for (auto &p : stretched)
        p.y *= 3.F;
    const Reference long_ref(stretched, s.indices);
    const auto aligned = [&](bool follow) {
        AutoOptions o;
        o.target_faces = 1200;
        o.follow_forms = follow;
        const Mesh r = auto_retopo(long_ref, o);
        std::size_t good = 0, all = 0;
        for (const auto &f : r.faces)
            for (std::uint8_t k = 0; k < f.n; ++k) {
                const Vec3 a = r.positions[f.v[k]];
                const Vec3 b = r.positions[f.v[(k + 1U) % f.n]];
                if (std::abs(a.y) > 1.5F || std::abs(b.y) > 1.5F)
                    continue; // the waist, away from the poles
                const Vec3 d{b.x - a.x, b.y - a.y, b.z - a.z};
                const float len = distance(a, b);
                if (len < 1e-6F)
                    continue;
                const float c = std::abs(d.y) / len;
                good += c > 0.94F || c < 0.17F ? 1 : 0;
                ++all;
            }
        const auto ratio = [&] {
            return static_cast<double>(good) / static_cast<double>(all);
        };
        const auto st2 = r.stats();
        std::cout << (follow ? "follow" : "even")
                  << " on an ellipsoid: " << st2.quads << " quads, "
                  << st2.poles << " poles, " << st2.boundary_edges
                  << " open; aligned " << (all ? 100.0 * ratio() : 0.0)
                  << "%\n";
        return all ? ratio() : 0.0;
    };
    const double even = aligned(false), follow = aligned(true);
    require(follow > even + 0.15,
            "following forms does not align the loops with the shape");
}

} // namespace

int main() {
    reference_queries();
    faces_and_edges();
    triangulate_round_trip();
    auto_quads();
    relax_and_mirror();
    obj_keeps_quads();
    auto_mirrored();
    follow_forms();
    std::cout << "retopo tests passed\n";
    return 0;
}
