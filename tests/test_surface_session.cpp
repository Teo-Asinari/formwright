// The surface sculpt session, measured: undo and redo restore the exact state
// through topology changes, a stroke's record costs its region and not the
// mesh, the journal replays to the same state and survives a torn tail,
// results are bit-identical at any thread count, and voxels and surfaces turn
// into each other without losing volume.
#include "dcc/sculpt_session.hpp"
#include "dcc/surface_sculpt.hpp"
#include "scratch_path.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface session test failed at line " +
                                 std::to_string(where.line()));
}
double volume_of(const dcc::Mesh &m) {
    double v = 0.0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const auto a = m.vertices[m.indices[i]].position,
                   b = m.vertices[m.indices[i + 1]].position,
                   c = m.vertices[m.indices[i + 2]].position;
        v += (static_cast<double>(a.x) * (static_cast<double>(b.y) * c.z -
                                          static_cast<double>(b.z) * c.y) -
              static_cast<double>(a.y) * (static_cast<double>(b.x) * c.z -
                                          static_cast<double>(b.z) * c.x) +
              static_cast<double>(a.z) * (static_cast<double>(b.x) * c.y -
                                          static_cast<double>(b.y) * c.x)) /
             6.0;
    }
    return v;
}
// A stroke around the sphere at latitude `z`, `dabs` dabs long.
void arc(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &b, float z,
         float from, int events) {
    s.begin();
    const float ring = std::sqrt(std::max(0.0F, 1.0F - z * z));
    for (int i = 0; i < events; ++i) {
        const float a = from + 0.04F * static_cast<float>(i);
        const dcc::Vec3 outside{2.0F * ring * std::cos(a),
                                2.0F * ring * std::sin(a), 2.0F * z};
        if (const auto hit =
                s.stroke_point(outside, {-outside.x, -outside.y, -outside.z}))
            (void)s.dab(hit->point, b);
    }
    s.finish();
}
dcc::SurfaceBrush brush(dcc::SurfaceBrushMode mode, float radius) {
    dcc::SurfaceBrush b;
    b.mode = mode;
    b.radius = radius;
    return b;
}
// Every brush once, with dynamic topology, on a fresh sphere; the state hash.
std::uint64_t workout() {
    auto s = dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.0F, 5));
    arc(s, brush(dcc::SurfaceBrushMode::draw, 0.25F), 0.3F, 0.0F, 30);
    arc(s, brush(dcc::SurfaceBrushMode::clay_strips, 0.2F), -0.2F, 0.5F, 30);
    arc(s, brush(dcc::SurfaceBrushMode::smooth, 0.3F), 0.3F, 0.2F, 20);
    auto crease = brush(dcc::SurfaceBrushMode::crease, 0.15F);
    crease.symmetry_x = true;
    arc(s, crease, 0.0F, 0.1F, 30);
    auto hook = brush(dcc::SurfaceBrushMode::snake_hook, 0.2F);
    s.begin();
    (void)s.dab({0, 0, 1}, hook);
    for (int i = 1; i <= 10; ++i)
        (void)s.dab({0.02F * static_cast<float>(i), 0,
                     1 + 0.05F * static_cast<float>(i)},
                    hook);
    s.finish();
    return s.surface().state_hash();
}
} // namespace

int main() {
    std::cout << std::unitbuf;
    using dcc::SurfaceBrushMode;
    const auto sphere =
        dcc::make_surface_icosphere(1.0F, 5); // 20480 triangles

    // --- undo and redo are exact through topology
    // ------------------------------------
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
        const auto h0 = s.surface().state_hash();
        arc(s, brush(SurfaceBrushMode::draw, 0.2F), 0.0F, 0.0F, 25);
        const auto h1 = s.surface().state_hash();
        const auto t1 = s.surface().triangle_count();
        arc(s, brush(SurfaceBrushMode::snake_hook, 0.2F), 0.5F, 0.0F, 1);
        auto clay = brush(SurfaceBrushMode::clay, 0.3F);
        clay.invert = true;
        arc(s, clay, 0.5F, 1.0F, 25);
        const auto h2 = s.surface().state_hash();
        require(h1 != h0 && h2 != h1 && t1 != sphere.indices.size() / 3);
        require(s.undo() && s.surface().state_hash() == h1);
        require(s.undo() && s.surface().state_hash() == h0);
        require(s.surface().triangle_count() == sphere.indices.size() / 3 &&
                !s.undo());
        require(s.redo() && s.surface().state_hash() == h1);
        require(s.redo() && s.surface().state_hash() == h2 && !s.redo());
        const auto q = s.surface().quality();
        require(q.manifold() && q.boundary_edges == 0);
        // The renderer's view survives the round trip: every triangle is in a
        // chunk.
        std::size_t drawn = 0;
        for (const auto id : s.chunk_ids())
            drawn += s.chunk(id)->indices.size() / 3;
        require(drawn == s.surface().triangle_count());
    }

    // --- screen-space lasso masks pass through the surface and undo exactly
    // -----------------------------------------------------------------------
    {
        const auto path =
            dcc::test::scratch_path("formwright_surface_gesture_test");
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.0F, 3), path);
        const auto projection = dcc::sculpt_ortho_xy(-1.1F, 1.1F, -1.1F, 1.1F);
        using Point = dcc::SurfaceSculptSession::MaskGesturePoint;
        const std::array<Point, 4> right{
            {{0.5F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.5F, 1.0F}}};
        const auto clean = s.surface().state_hash();
        require(s.apply_mask_gesture(projection, right));
        std::size_t masked = 0;
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            const auto position = s.surface().position(v);
            if (position.x > 0.01F)
                require(s.surface().mask(v) == 1.0F);
            if (position.x < -0.01F)
                require(s.surface().mask(v) == 0.0F);
            if (s.surface().mask(v) > 0.5F)
                ++masked;
        }
        require(masked > 0 && masked < s.surface().vertex_count());
        const auto applied = s.surface().state_hash();
        require(s.undo() && s.surface().state_hash() == clean);
        require(s.redo() && s.surface().state_hash() == applied);
        require(s.apply_mask_gesture(projection, right, true));
        require(s.surface().state_hash() == clean);

        const std::array<Point, 3> invalid{
            {{0.0F, 0.0F}, {NAN, 0.5F}, {1.0F, 1.0F}}};
        bool rejected = false;
        try {
            (void)s.apply_mask_gesture(projection, invalid);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected && s.surface().state_hash() == clean);
        const auto recovered = dcc::SurfaceSculptSession::recover(
            dcc::make_surface_icosphere(1.0F, 3), path);
        require(recovered.surface().state_hash() == clean);
        dcc::test::remove_scratch(path);
    }

    // --- topology auto-mask isolates coincident disconnected components ----
    {
        auto doubled = dcc::make_surface_icosphere(1.0F, 2);
        const auto component_vertices = doubled.vertices.size();
        const auto component_copy = doubled.vertices;
        const auto component_indices = doubled.indices;
        doubled.vertices.insert(doubled.vertices.end(), component_copy.begin(),
                                component_copy.end());
        for (std::size_t i = component_vertices; i < doubled.vertices.size();
             ++i)
            doubled.vertices[i].position.x += 0.05F;
        for (const auto index : component_indices)
            doubled.indices.push_back(
                index + static_cast<std::uint32_t>(component_vertices));

        auto isolated = dcc::SurfaceSculptSession::from_mesh(doubled);
        isolated.detail().mode = dcc::DetailMode::off;
        auto connected = brush(SurfaceBrushMode::draw, 0.45F);
        connected.auto_mask_topology = true;
        isolated.begin();
        require(isolated.dab({0.0F, 0.0F, 1.0F}, connected));
        isolated.finish();
        bool first_moved = false;
        bool second_moved = false;
        for (std::size_t i = 0; i < component_vertices; ++i) {
            first_moved = first_moved || isolated.surface().position(
                                             static_cast<std::uint32_t>(i)) !=
                                             doubled.vertices[i].position;
            second_moved =
                second_moved ||
                isolated.surface().position(
                    static_cast<std::uint32_t>(i + component_vertices)) !=
                    doubled.vertices[i + component_vertices].position;
        }
        require(first_moved != second_moved);

        auto unrestricted = dcc::SurfaceSculptSession::from_mesh(doubled);
        unrestricted.detail().mode = dcc::DetailMode::off;
        connected.auto_mask_topology = false;
        unrestricted.begin();
        require(unrestricted.dab({0.0F, 0.0F, 1.0F}, connected));
        unrestricted.finish();
        first_moved = false;
        second_moved = false;
        for (std::size_t i = 0; i < component_vertices; ++i)
            first_moved = first_moved || unrestricted.surface().position(
                                             static_cast<std::uint32_t>(i)) !=
                                             doubled.vertices[i].position;
        for (std::size_t i = component_vertices; i < doubled.vertices.size();
             ++i)
            second_moved =
                second_moved || unrestricted.surface().position(
                                    static_cast<std::uint32_t>(i)) !=
                                    doubled.vertices[i].position;
        require(first_moved && second_moved);
    }

    // --- a stroke's record is its region, not the mesh
    // -----------------------------------
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.0F, 7)); // 327680 triangles
        const auto mesh_bytes = s.surface().memory_bytes();
        arc(s, brush(SurfaceBrushMode::draw, 0.08F), 0.0F, 0.0F, 10);
        const auto short_stroke = s.last_record_bytes();
        arc(s, brush(SurfaceBrushMode::draw, 0.08F), 0.5F, 0.0F, 20);
        const auto long_stroke = s.last_record_bytes();
        std::cout << "  record: " << short_stroke
                  << " bytes for a 10-event stroke, " << long_stroke
                  << " for 20, against " << mesh_bytes << " for the mesh\n";
        require(short_stroke > 0 && short_stroke * 50 < mesh_bytes);
        require(long_stroke > short_stroke * 3 / 2 &&
                long_stroke < short_stroke * 3);
        require(s.history_bytes() == short_stroke + long_stroke);
    }

    // --- the journal
    // ------------------------------------------------------------------------
    {
        const auto path =
            dcc::test::scratch_path("formwright_surface_journal", ".bin");
        std::vector<std::uint64_t> hashes;
        std::uintmax_t before_last = 0;
        {
            auto s = dcc::SurfaceSculptSession::from_mesh(sphere, path);
            arc(s, brush(SurfaceBrushMode::draw, 0.2F), 0.0F, 0.0F, 20);
            arc(s, brush(SurfaceBrushMode::crease, 0.15F), 0.4F, 0.0F, 20);
            require(s.undo() && s.redo());
            require(s.invert_mask() && s.undo());
            hashes.push_back(s.surface().state_hash());
            before_last = std::filesystem::file_size(path);
            arc(s, brush(SurfaceBrushMode::inflate, 0.25F), -0.4F, 0.0F, 20);
            hashes.push_back(s.surface().state_hash());
        }
        {
            auto r = dcc::SurfaceSculptSession::recover(sphere, path);
            require(r.surface().state_hash() == hashes.back());
            require(r.surface().quality().manifold());
            // Undo history is recovered with it.
            require(r.undo() && r.surface().state_hash() == hashes.front());
        }
        // A torn last record: recovery stops before it and cuts it off, and
        // the journal takes new records again.
        std::filesystem::resize_file(path, before_last + 37);
        {
            auto r = dcc::SurfaceSculptSession::recover(sphere, path);
            require(r.surface().state_hash() == hashes.front());
            require(std::filesystem::file_size(path) == before_last);
            arc(r, brush(SurfaceBrushMode::draw, 0.2F), -0.5F, 2.0F, 15);
            const auto again = r.surface().state_hash();
            auto rr = dcc::SurfaceSculptSession::recover(sphere, path);
            require(rr.surface().state_hash() == again);
        }
        // A journal for another mesh is refused, not replayed onto this one.
        bool refused = false;
        try {
            (void)dcc::SurfaceSculptSession::recover(
                dcc::make_surface_icosphere(1.0F, 4), path);
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused);
        dcc::test::remove_scratch(path);
    }

    // --- bit-identical at any thread count
    // ------------------------------------------------------
    {
        dcc::set_sculpt_threads(1);
        const auto one = workout();
        dcc::set_sculpt_threads(16);
        const auto many = workout();
        const auto again = workout();
        std::cout << "  determinism: " << std::hex << one << " / " << many
                  << std::dec << " at 1 and " << dcc::sculpt_threads()
                  << " threads\n";
        require(one == many && many == again);
    }

    // --- voxels to surface and back
    // ----------------------------------------------------------------
    {
        const float voxel = 0.02F;
        const int radius = 30;
        dcc::SparseVoxelVolume volume(voxel);
        for (int z = -radius - 4; z <= radius + 4; ++z)
            for (int y = -radius - 4; y <= radius + 4; ++y)
                for (int x = -radius - 4; x <= radius + 4; ++x) {
                    const float d =
                        static_cast<float>(radius) -
                        std::sqrt(static_cast<float>(x * x + y * y + z * z));
                    if (const float density = dcc::sculpt_density_of(d);
                        density > 0.F)
                        volume.set_density({x, y, z}, density);
                }
        dcc::SculptSession voxels(volume);
        const auto extracted = voxels.mesh();
        auto s = dcc::SurfaceSculptSession::from_mesh(extracted);
        const auto q = s.surface().quality();
        require(q.manifold() && q.boundary_edges == 0 && q.folded == 0);
        const double v_voxel = volume_of(extracted),
                     v_surface = volume_of(s.mesh());
        require(std::abs(v_surface - v_voxel) < 1e-4 * v_voxel);
        // Sculpt on the surface, then back to voxels: the volume carries over.
        arc(s, brush(SurfaceBrushMode::draw, 0.15F), 0.0F, 0.0F, 30);
        const auto sculpted = s.mesh();
        const auto back = dcc::SparseVoxelVolume::voxelize(sculpted, voxel);
        const double v_back = volume_of(back.extract_surface(dcc::MeshId{1}));
        std::cout << "  voxel -> surface volume " << v_surface / v_voxel
                  << ", surface -> voxel " << v_back / volume_of(sculpted)
                  << "\n";
        require(std::abs(v_back - volume_of(sculpted)) <
                0.02 * volume_of(sculpted));
    }

    // --- a stroke raycasts the surface it began with
    // -----------------------------------------------
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
        auto b = brush(SurfaceBrushMode::draw, 0.3F);
        b.strength = 1.F;
        s.begin();
        const auto first = s.stroke_point({0, 0, 3}, {0, 0, -1});
        require(first.has_value());
        for (int i = 0; i < 12; ++i)
            (void)s.dab({first->point.x + 0.01F * static_cast<float>(i % 2),
                         first->point.y, first->point.z},
                        b);
        const auto during = s.stroke_point({0, 0, 3}, {0, 0, -1});
        const auto live = s.hit({0, 0, 3}, {0, 0, -1});
        require(during && live &&
                std::abs(during->point.z - first->point.z) < 1e-5F &&
                live->point.z > first->point.z + 0.01F);
        s.finish();
        // A dab re-reports only the leaves it touched.
        (void)s.take_chunk_changes();
        arc(s, brush(SurfaceBrushMode::draw, 0.1F), 0.0F, 0.0F, 1);
        const auto changes = s.take_chunk_changes();
        require(!changes.rebuilt && !changes.ids.empty() &&
                changes.ids.size() < s.surface().leaf_count());
    }
    // A surface -> voxel -> surface conversion keeps both protected regions
    // and transient Pose weights, without inventing an undo record.
    {
        const auto small = dcc::make_surface_icosphere(1.0F, 2);
        auto source = dcc::SurfaceSculptSession::from_mesh(small);
        require(source.invert_mask());
        require(source.invert_pose());
        constexpr float voxel = 0.15F;
        const auto remeshed =
            dcc::SparseVoxelVolume::voxelize(source.mesh(), voxel)
                .remesh(dcc::MeshId{1});
        require(!remeshed.indices.empty());
        auto target = dcc::SurfaceSculptSession::from_mesh(remeshed);
        target.reproject_selection_from(source.surface(), voxel * 4.F);
        require(!target.can_undo());
        std::size_t masked = 0;
        std::size_t posed = 0;
        for (std::uint32_t v = 0; v < target.surface().vertex_capacity(); ++v)
            if (target.surface().vertex_alive(v)) {
                if (target.surface().mask(v) > 0.5F)
                    ++masked;
                if (target.surface().pose_weight(v) > 0.5F)
                    ++posed;
            }
        require(masked > 0);
        require(posed == masked);
        require(target.surface().triangle_count() !=
                source.surface().triangle_count());
    }
    // A remesh is one undo record on the same stack as mask edits. Undoing
    // it restores the previous surface; a later edit drops its redo.
    {
        const auto small = dcc::make_surface_icosphere(1.0F, 2);
        auto session = dcc::SurfaceSculptSession::from_mesh(small);
        require(session.invert_mask());
        const auto before = session.surface().triangle_count();
        constexpr float voxel = 0.15F;
        const auto remeshed =
            dcc::SparseVoxelVolume::voxelize(session.mesh(), voxel)
                .remesh(dcc::MeshId{1});
        require(!remeshed.indices.empty());
        auto next = dcc::SurfaceMesh::from_mesh(remeshed);
        require(session.replace_mesh(std::move(next), &session.surface(),
                                     voxel * 4.F));
        const auto after = session.surface().triangle_count();
        require(after != before);
        require(session.can_undo());
        require(session.undo());
        require(session.surface().triangle_count() == before);
        require(session.can_undo());
        require(session.can_redo());
        require(session.undo());
        require(!session.can_undo());
        require(session.redo());
        require(session.redo());
        require(session.surface().triangle_count() == after);
        require(session.undo());
        require(session.clear_mask());
        require(!session.can_redo());
        session.begin();
        auto blocked = dcc::SurfaceMesh::from_mesh(remeshed);
        require(!session.replace_mesh(std::move(blocked)));
        session.finish();
    }
    std::cout << "surface session tests passed\n";
}
