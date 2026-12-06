// The surface mesh's topology, measured: import repairs what it is given into
// a manifold, split / collapse / flip keep it one, an edit record restores the
// exact state either way, the leaves report exactly what changed, and refine
// leaves the edges inside the brush within the detail it was asked for.
#include "dcc/surface_mesh.hpp"
#include "dcc/surface_sculpt.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface mesh test failed at line " +
                                 std::to_string(where.line()));
}
float distance(dcc::Vec3 a, dcc::Vec3 b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
bool closed_sound(const dcc::SurfaceMesh &m) {
    const auto q = m.quality();
    // Euler characteristic of a sphere: V - E + F = 2, with E = 3F / 2 when
    // closed.
    const auto v = static_cast<long long>(q.vertices),
               f = static_cast<long long>(q.triangles);
    const bool ok = q.manifold() && q.boundary_edges == 0 && q.folded == 0 &&
                    f % 2 == 0 && v - 3 * f / 2 + f == 2;
    if (!ok)
        std::cerr << "  unsound: V " << v << " F " << f << " boundary "
                  << q.boundary_edges << " nm-edges " << q.non_manifold_edges
                  << " nm-verts " << q.non_manifold_vertices << " degenerate "
                  << q.degenerate << " folded " << q.folded << "\n";
    return ok;
}
dcc::Mesh two_tetrahedra_sharing_an_edge() {
    // Edge (0, 1) is shared by four triangles: two tetrahedra hinged on it.
    dcc::Mesh m{dcc::MeshId{1}, "hinge"};
    const dcc::Vec3 p[]{{0, 0, 0},       {0, 0, 1},     {1, 0, 0.5F},
                        {0.5F, 1, 0.5F}, {-1, 0, 0.5F}, {-0.5F, -1, 0.5F}};
    for (const auto &v : p)
        m.vertices.push_back({v, {}});
    m.indices = {0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3,  // tetrahedron 0 1 2 3
                 0, 1, 4, 0, 4, 5, 0, 5, 1, 1, 5, 4}; // tetrahedron 0 1 4 5
    return m;
}
} // namespace

int main() {
    std::cout << std::unitbuf;
    using dcc::SurfaceMesh;
    // --- import
    // ---------------------------------------------------------------
    const auto sphere_mesh = dcc::make_surface_icosphere(1.0F, 3);
    auto sphere = SurfaceMesh::from_mesh(sphere_mesh);
    require(sphere.triangle_count() == 1280 && sphere.vertex_count() == 642);
    require(closed_sound(sphere));
    require(sphere.quality().min_angle_deg > 50.0F);
    const auto round = sphere.to_mesh(dcc::MeshId{2}, "round");
    require(round.vertices.size() == 642 && round.indices.size() == 1280 * 3);

    // A cube split for hard normals welds back to eight corners.
    const auto cube =
        SurfaceMesh::from_mesh(dcc::make_cube_mesh(dcc::MeshId{1}));
    require(cube.vertex_count() == 8 && cube.triangle_count() == 12);
    require(closed_sound(cube));

    // Four triangles on one edge: cut open, then every vertex is one fan.
    const auto hinge =
        SurfaceMesh::from_mesh(two_tetrahedra_sharing_an_edge());
    const auto hq = hinge.quality();
    require(hq.manifold() && hq.triangles == 8 && hq.boundary_edges > 0);
    // Two cubes touching at one corner: the shared vertex becomes two.
    {
        auto a = dcc::make_cube_mesh(dcc::MeshId{1});
        auto b = dcc::make_cube_mesh(dcc::MeshId{1});
        dcc::Vec3 corner = a.vertices[0].position;
        for (const auto &v : a.vertices)
            if (v.position.x >= corner.x && v.position.y >= corner.y &&
                v.position.z >= corner.z)
                corner = v.position;
        dcc::Vec3 low = b.vertices[0].position;
        for (const auto &v : b.vertices)
            if (v.position.x <= low.x && v.position.y <= low.y &&
                v.position.z <= low.z)
                low = v.position;
        const auto base = static_cast<std::uint32_t>(a.vertices.size());
        for (auto v : b.vertices) {
            v.position = {v.position.x - low.x + corner.x,
                          v.position.y - low.y + corner.y,
                          v.position.z - low.z + corner.z};
            a.vertices.push_back(v);
        }
        for (const auto i : b.indices)
            a.indices.push_back(i + base);
        const auto bowtie = SurfaceMesh::from_mesh(a);
        const auto bq = bowtie.quality();
        require(bq.manifold() && bq.boundary_edges == 0 &&
                bowtie.vertex_count() == 16);
    }

    // --- operations keep a closed manifold
    // ----------------------------------------
    {
        auto m = SurfaceMesh::from_mesh(sphere_mesh);
        std::mt19937 rng(7);
        std::size_t splits = 0, collapses = 0, flips = 0;
        for (int i = 0; i < 3000; ++i) {
            std::uniform_int_distribution<std::uint32_t> pick(
                0, static_cast<std::uint32_t>(m.triangle_capacity() * 3 - 1));
            const std::uint32_t c = pick(rng);
            if (!m.triangle_alive(c / 3))
                continue;
            const int op = i % 3;
            if (op == 0) {
                (void)m.split_edge(c);
                ++splits;
            } else if (op == 1) {
                const auto t = m.triangle(c / 3);
                const std::uint32_t a = t[(c % 3 + 1) % 3],
                                    b = t[(c % 3 + 2) % 3];
                const dcc::Vec3 pa = m.position(a), pb = m.position(b);
                const dcc::Vec3 mid{0.5F * (pa.x + pb.x), 0.5F * (pa.y + pb.y),
                                    0.5F * (pa.z + pb.z)};
                if (m.can_collapse(c, mid, 10.0F)) {
                    m.collapse_edge(c, mid);
                    ++collapses;
                }
            } else if (m.can_flip(c, 0.5F)) {
                m.flip_edge(c);
                ++flips;
            }
            if (i % 250 == 0) {
                m.finish();
                require(closed_sound(m));
            }
        }
        m.finish();
        require(closed_sound(m));
        std::cout << "  random ops: " << splits << " splits, " << collapses
                  << " collapses, " << flips << " flips\n";
        require(splits > 500 && collapses > 100 && flips > 20);
    }

    // --- an edit record restores exactly
    // ------------------------------------------------
    {
        auto m = SurfaceMesh::from_mesh(sphere_mesh);
        const auto before = m.state_hash();
        m.begin_edit();
        for (std::uint32_t t = 0; t < 200; t += 3)
            (void)m.split_edge(3 * t);
        std::vector<std::uint32_t> ids{0, 1, 2};
        std::vector<dcc::Vec3> to;
        for (const auto v : ids) {
            const auto p = m.position(v);
            to.push_back({p.x * 1.2F, p.y * 1.2F, p.z * 1.2F});
        }
        m.move_vertices(ids, to);
        const auto edit = m.end_edit();
        const auto after = m.state_hash();
        require(before != after && !edit.empty());
        m.apply_edit(edit, false);
        require(m.state_hash() == before);
        m.apply_edit(edit, true);
        require(m.state_hash() == after);
        require(closed_sound(m));
    }

    // --- leaves: split as they fill, report only what changed
    // ------------------------------
    {
        auto m = SurfaceMesh::from_mesh(
            dcc::make_surface_icosphere(1.0F, 6)); // 81920 triangles
        const auto first = m.take_chunk_changes();
        require(first.rebuilt && first.ids.size() == m.leaf_count() &&
                m.leaf_count() >= 40);
        std::size_t drawn = 0;
        for (const auto id : first.ids)
            drawn += m.chunk(id)->indices.size() / 3;
        require(drawn == m.triangle_count());
        // A small move near +z re-reports a handful of leaves, not the mesh.
        std::vector<std::uint32_t> near;
        m.vertices_in_sphere({0, 0, 1}, 0.05F, near);
        std::vector<dcc::Vec3> raised;
        for (const auto v : near) {
            auto p = m.position(v);
            p.z += 0.01F;
            raised.push_back(p);
        }
        m.move_vertices(near, raised);
        const auto small = m.take_chunk_changes();
        require(!small.rebuilt && !small.ids.empty() && small.ids.size() <= 6);
        // Filling one region past a leaf's capacity splits the leaf.
        const auto leaves = m.leaf_count();
        (void)m.refine({0, 0, 1}, 0.3F, 0.004F, dcc::RefineMode::split_only,
                       20000);
        require(m.leaf_count() > leaves);
        std::size_t total = 0;
        const auto all = m.chunk_ids();
        for (const auto id : all)
            total += m.chunk(id)->indices.size() / 3;
        require(total == m.triangle_count());
        require(closed_sound(m));
    }

    // --- raycast, now and as the edit began
    // -----------------------------------------------
    {
        auto m = SurfaceMesh::from_mesh(dcc::make_surface_icosphere(1.0F, 4));
        const auto hit = m.raycast({0, 0, 5}, {0, 0, -1});
        require(hit && std::abs(hit->point.z - 1.0F) < 0.01F &&
                hit->normal.z > 0.99F);
        require(!m.raycast({3, 0, 5}, {0, 0, -1}));
        m.begin_edit();
        std::vector<std::uint32_t> near;
        m.vertices_in_sphere({0, 0, 1}, 0.3F, near);
        std::vector<dcc::Vec3> raised;
        for (const auto v : near) {
            auto p = m.position(v);
            p.z += 0.2F;
            raised.push_back(p);
        }
        m.move_vertices(near, raised);
        (void)m.refine({0, 0, 1.2F}, 0.3F, 0.02F, dcc::RefineMode::split_only,
                       5000);
        const auto now = m.raycast({0, 0, 5}, {0, 0, -1});
        const auto then = m.raycast({0, 0, 5}, {0, 0, -1}, true);
        require(now && then && now->point.z > 1.15F &&
                std::abs(then->point.z - hit->point.z) < 1e-5F);
        (void)m.end_edit();
    }

    // --- refine honours its detail inside the brush and nowhere else
    // -------------------------
    {
        auto m = SurfaceMesh::from_mesh(
            dcc::make_surface_icosphere(1.0F, 4)); // edges about 0.075
        const dcc::Vec3 centre{0, 0, 1};
        std::vector<std::uint32_t> far_ids;
        m.vertices_in_sphere({0, 0, -1}, 0.5F, far_ids);
        std::vector<dcc::Vec3> far_before;
        for (const auto v : far_ids)
            far_before.push_back(m.position(v));
        const float edge = 0.02F;
        for (int i = 0; i < 20; ++i)
            (void)m.refine(centre, 0.4F, edge,
                           dcc::RefineMode::split_and_collapse, 4000);
        // Every edge with its midpoint well inside the brush is within detail.
        float longest = 0.0F;
        for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t) {
            if (!m.triangle_alive(t))
                continue;
            const auto tri = m.triangle(t);
            for (int k = 0; k < 3; ++k) {
                const auto a = m.position(tri[static_cast<std::size_t>(k)]),
                           b = m.position(
                               tri[static_cast<std::size_t>((k + 1) % 3)]);
                const dcc::Vec3 mid{0.5F * (a.x + b.x), 0.5F * (a.y + b.y),
                                    0.5F * (a.z + b.z)};
                if (distance(mid, centre) < 0.3F)
                    longest = std::max(longest, distance(a, b));
            }
        }
        std::cout << "  refine: longest edge inside the brush " << longest
                  << " (detail " << edge << ")\n";
        require(longest <= edge * 1.001F);
        for (std::size_t i = 0; i < far_ids.size(); ++i) {
            require(m.vertex_alive(far_ids[i]));
            require(m.position(far_ids[i]) == far_before[i]);
        }
        const auto q = m.quality();
        std::cout << "  refine: min angle " << q.min_angle_deg
                  << ", below floor " << q.below_floor << "\n";
        require(closed_sound(m) && q.below_floor == 0);
        // And coarsening: a detail far above the edges collapses them.
        auto c = SurfaceMesh::from_mesh(
            dcc::make_surface_icosphere(1.0F, 5)); // edges about 0.038
        const auto inside = [&](const SurfaceMesh &s) {
            std::size_t n = 0;
            for (std::uint32_t t = 0; t < s.triangle_capacity(); ++t) {
                if (!s.triangle_alive(t))
                    continue;
                bool all = true;
                for (const auto v : s.triangle(t))
                    all = all && distance(s.position(v), centre) < 0.4F;
                n += all ? 1U : 0U;
            }
            return n;
        };
        const auto count = inside(c);
        for (int i = 0; i < 20; ++i)
            (void)c.refine(centre, 0.5F, 0.2F, dcc::RefineMode::collapse_only,
                           4000);
        const auto cq = c.quality();
        std::cout << "  coarsen: " << count << " -> " << inside(c)
                  << " triangles inside the brush, min angle "
                  << cq.min_angle_deg << "\n";
        // Edges under 0.4 of the detail collapse: from 0.038 toward 0.08 and
        // past, a quarter of the triangles or fewer.
        require(inside(c) * 4 < count && closed_sound(c) &&
                cq.below_floor == 0);
    }
    std::cout << "surface mesh tests passed\n";
}
