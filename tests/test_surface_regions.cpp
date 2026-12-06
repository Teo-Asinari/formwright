// Partial visibility and face sets on the surface sculpt: hidden triangles
// leave drawing, raycasts and brushes; face sets are painted by gesture and
// brush, survive dynamic topology, drive isolation, masking and
// auto-masking, and every change undoes, redoes and replays exactly.
#include "dcc/surface_sculpt.hpp"
#include "scratch_path.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface regions test failed at line " +
                                 std::to_string(where.line()));
}

using Point = dcc::SurfaceSculptSession::MaskGesturePoint;
// The +x half of the view, for a unit sphere framed in [-1.1, 1.1].
const std::vector<Point> kRight{
    {0.5F, 0.F}, {1.F, 0.F}, {1.F, 1.F}, {0.5F, 1.F}};

dcc::SculptScreenProjection front_view() {
    return dcc::sculpt_ortho_xy(-1.1F, 1.1F, -1.1F, 1.1F);
}

dcc::Vec3 centroid(const dcc::SurfaceMesh &mesh, std::uint32_t t) {
    const auto v = mesh.triangle(t);
    const auto a = mesh.position(v[0]), b = mesh.position(v[1]),
               c = mesh.position(v[2]);
    return {(a.x + b.x + c.x) / 3.F, (a.y + b.y + c.y) / 3.F,
            (a.z + b.z + c.z) / 3.F};
}

// A live triangle clearly on one side of x = 0; one centred on the plane
// could go either way.
bool on_side(const dcc::SurfaceMesh &mesh, std::uint32_t t) {
    return mesh.triangle_alive(t) && std::abs(centroid(mesh, t).x) > 1e-4F;
}

std::size_t drawn_triangles(const dcc::SurfaceSculptSession &s) {
    std::size_t indices = 0;
    for (const auto id : s.chunk_ids())
        if (const auto *chunk = s.chunk(id))
            indices += chunk->indices.size();
    return indices / 3;
}

dcc::SurfaceSculptSession sphere(const std::filesystem::path &journal = {}) {
    return dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.F, 4), journal);
}

void stroke(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &brush,
            std::vector<dcc::Vec3> points) {
    s.begin();
    for (const auto p : points)
        static_cast<void>(s.dab(p, brush, 1.F));
    s.finish();
}

} // namespace

int main() {
    // Hiding by gesture: the +x half leaves drawing and raycasts, and undo
    // and redo are exact.
    {
        auto s = sphere();
        const auto clean = s.surface().state_hash();
        const auto all = drawn_triangles(s);
        require(s.hide_gesture(front_view(), kRight));
        const auto &mesh = s.surface();
        require(mesh.hidden_count() > 0);
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            if (on_side(mesh, t))
                require(mesh.triangle_hidden(t) ==
                        (centroid(mesh, t).x > 0.F));
        require(drawn_triangles(s) == all - mesh.hidden_count());
        // A ray from +x passes through the hidden half and meets the far
        // side from within.
        const auto hit = s.hit({2.F, 0.F, 0.F}, {-1.F, 0.F, 0.F});
        require(hit && hit->point.x < -0.9F);
        const auto hidden = mesh.state_hash();
        require(s.undo() && mesh.state_hash() == clean &&
                mesh.hidden_count() == 0);
        require(s.redo() && mesh.state_hash() == hidden);

        // Brushes pass hidden vertices by, and dynamic topology pauses
        // beside them.
        std::vector<dcc::Vec3> before(mesh.vertex_capacity());
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
            before[v] = mesh.position(v);
        dcc::SurfaceBrush draw;
        draw.radius = 0.5F;
        stroke(s, draw, {{-0.15F, 0.F, 0.99F}, {-0.15F, 0.1F, 0.98F}});
        require(s.last_effect().topology.total() == 0);
        std::size_t moved = 0;
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
            if (!mesh.vertex_alive(v))
                continue;
            const bool still = mesh.position(v) == before[v];
            if (mesh.vertex_hidden(v))
                require(still);
            moved += still ? 0U : 1U;
        }
        require(moved > 0);

        // Inverting swaps the halves; showing everything clears it.
        const auto count = mesh.hidden_count();
        require(s.invert_visibility());
        require(mesh.hidden_count() == mesh.triangle_count() - count);
        require(s.show_all() && mesh.hidden_count() == 0);
        require(!s.show_all());
    }

    // Face sets by gesture, isolation, hiding by face set, and masking by
    // face set.
    {
        auto s = sphere();
        const auto &mesh = s.surface();
        require(s.next_face_set() == 1);
        require(s.face_set_gesture(front_view(), kRight));
        require(s.next_face_set() == 2);
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            if (on_side(mesh, t))
                require(mesh.face_set(t) ==
                        (centroid(mesh, t).x > 0.F ? 1U : 0U));
        require(s.face_set_near({1.F, 0.F, 0.F}, 0.2F) == 1);
        require(s.face_set_near({-1.F, 0.F, 0.F}, 0.2F) == 0);

        require(s.isolate_face_set(1));
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            if (mesh.triangle_alive(t))
                require(mesh.triangle_hidden(t) == (mesh.face_set(t) != 1));
        require(s.show_all());
        require(s.hide_face_set(1));
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            if (mesh.triangle_alive(t))
                require(mesh.triangle_hidden(t) == (mesh.face_set(t) == 1));
        require(s.show_all());
        require(!s.isolate_face_set(7));

        require(s.mask_face_set(1));
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
            if (mesh.vertex_alive(v) && mesh.position(v).x > 0.1F)
                require(mesh.mask(v) == 1.F);
            else if (mesh.vertex_alive(v) && mesh.position(v).x < -0.1F)
                require(mesh.mask(v) == 0.F);
    }

    // Growing and shrinking a set by one ring of triangles, a set from the
    // mask, and one set per loose part.
    {
        auto s = sphere();
        const auto &mesh = s.surface();
        const auto count = [&](std::uint32_t id) {
            std::size_t n = 0;
            for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
                n += mesh.triangle_alive(t) && mesh.face_set(t) == id;
            return n;
        };
        require(s.face_set_gesture(front_view(), kRight));
        const auto base = count(1);
        require(s.grow_face_set(1) && count(1) > base);
        require(s.shrink_face_set(1) && count(1) == base);
        require(s.shrink_face_set(1) && count(1) < base);
        require(s.undo() && count(1) == base);
        require(!s.grow_face_set(9));

        require(!s.face_set_from_mask());
        require(s.mask_face_set(1));
        const auto next = s.next_face_set();
        require(s.face_set_from_mask());
        // Every triangle of set 1 is fully masked; the new set takes all of
        // them and set 1 is left empty.
        require(count(next) == base && count(1) == 0);

        require(!s.face_sets_from_parts());
        auto two = dcc::make_surface_icosphere(0.5F, 2);
        const auto one = two;
        for (auto vertex : one.vertices) {
            vertex.position.x += 2.F;
            two.vertices.push_back(vertex);
        }
        const auto offset = static_cast<std::uint32_t>(one.vertices.size());
        for (const auto index : one.indices)
            two.indices.push_back(index + offset);
        auto pair = dcc::SurfaceSculptSession::from_mesh(two);
        require(pair.face_sets_from_parts());
        const auto &pm = pair.surface();
        for (std::uint32_t t = 0; t < pm.triangle_capacity(); ++t)
            if (pm.triangle_alive(t))
                require(pm.face_set(t) == (centroid(pm, t).x > 1.F ? 2U : 1U));
    }

    // The Face Sets brush paints a new set each stroke, grows the one under
    // it when inverted, and face sets ride through dynamic topology.
    {
        auto s = sphere();
        const auto &mesh = s.surface();
        dcc::SurfaceBrush paint;
        paint.mode = dcc::SurfaceBrushMode::face_set;
        paint.radius = 0.3F;
        stroke(s, paint, {{0.F, 0.F, 1.F}});
        std::size_t first = 0;
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            first += mesh.triangle_alive(t) && mesh.face_set(t) == 1;
        require(first > 0);
        stroke(s, paint, {{0.F, 0.F, -1.F}});
        require(s.face_set_near({0.F, 0.F, -1.F}, 0.1F) == 2);
        auto grow = paint;
        grow.invert = true;
        stroke(s, grow, {{0.F, 0.F, 1.F}, {0.F, 0.4F, 0.92F}});
        std::size_t grown = 0;
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            grown += mesh.triangle_alive(t) && mesh.face_set(t) == 1;
        require(grown > first && s.next_face_set() == 3);

        // Draw with dynamic topology across set 1: every triangle stays in
        // some set it had, and set 1 still covers the pole.
        const auto triangles = mesh.triangle_count();
        dcc::SurfaceBrush draw;
        draw.radius = 0.4F;
        draw.strength = 0.8F;
        stroke(s, draw, {{0.F, -0.3F, 0.95F}, {0.F, 0.3F, 0.95F}});
        require(mesh.triangle_count() != triangles);
        // Centroid-based picking needs a radius that covers the coarser
        // triangles left by the default detail.
        require(s.face_set_near({0.F, 0.F, 1.05F}, draw.radius) == 1);
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t)
            if (mesh.triangle_alive(t))
                require(mesh.face_set(t) <= 2);
    }

    // Face-set auto-masking keeps a stroke to the set under its first dab.
    {
        auto s = sphere();
        const auto &mesh = s.surface();
        require(s.face_set_gesture(front_view(), kRight));
        s.detail().mode = dcc::DetailMode::off;
        std::vector<dcc::Vec3> before(mesh.vertex_capacity());
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
            before[v] = mesh.position(v);
        dcc::SurfaceBrush draw;
        draw.radius = 0.6F;
        draw.auto_mask_face_set = true;
        stroke(s, draw, {{0.2F, 0.F, 0.98F}});
        std::size_t moved = 0;
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
            if (!mesh.vertex_alive(v))
                continue;
            const bool still = mesh.position(v) == before[v];
            if (before[v].x < -0.05F)
                require(still);
            moved += still ? 0U : 1U;
        }
        require(moved > 0);
    }

    // Line Project: everything right of the line is flattened onto the
    // plane it sweeps; the rest, and undo, are exact.
    {
        auto s = sphere();
        const auto &mesh = s.surface();
        const auto clean = mesh.state_hash();
        // x > 0.55 on screen: u > (0.55 + 1.1) / 2.2.
        const float edge = 1.65F / 2.2F;
        const std::vector<Point> right{
            {edge, 0.F}, {1.F, 0.F}, {1.F, 1.F}, {edge, 1.F}};
        std::vector<dcc::Vec3> before(mesh.vertex_capacity());
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
            before[v] = mesh.position(v);
        require(s.project_gesture(front_view(), right, {0.55F, 0.F, 0.F},
                                  {1.F, 0.F, 0.F}));
        std::size_t flattened = 0;
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
            if (!mesh.vertex_alive(v))
                continue;
            if (before[v].x <= 0.55F) {
                require(mesh.position(v) == before[v]);
            } else {
                require(std::abs(mesh.position(v).x - 0.55F) < 1e-4F);
                ++flattened;
            }
        }
        require(flattened > 0 && mesh.quality().manifold());
        require(s.undo() && mesh.state_hash() == clean);
        // Nothing beyond the plane: nothing to do.
        require(!s.project_gesture(front_view(), right, {2.F, 0.F, 0.F},
                                   {1.F, 0.F, 0.F}));
    }

    // Out of the session and back: mesh() and regions() carry the face sets
    // and hidden triangles to a new session triangle for triangle.
    {
        auto s = sphere();
        require(s.face_set_gesture(front_view(), kRight));
        dcc::SurfaceBrush paint;
        paint.mode = dcc::SurfaceBrushMode::face_set;
        paint.radius = 0.3F;
        stroke(s, paint, {{-1.F, 0.F, 0.F}});
        const std::vector<Point> top{
            {0.F, 0.7F}, {1.F, 0.7F}, {1.F, 1.F}, {0.F, 1.F}};
        require(s.hide_gesture(front_view(), top));
        const auto mesh = s.mesh();
        const auto regions = s.regions();
        require(regions.face_sets.size() == mesh.indices.size() / 3 &&
                regions.hidden.size() == mesh.indices.size() / 3);
        const auto again =
            dcc::SurfaceSculptSession::from_mesh(mesh, {}, &regions);
        require(again.regions() == regions);
        require(again.surface().hidden_count() == s.surface().hidden_count());
        require(again.next_face_set() == s.next_face_set());
        // A plain surface has no regions to give.
        require(sphere().regions().empty());
    }

    // The journal replays hiding and face sets to the same surface.
    {
        const auto path =
            dcc::test::scratch_path("formwright_surface_regions_test");
        std::uint64_t expected{};
        {
            auto s = sphere(path);
            require(s.face_set_gesture(front_view(), kRight));
            require(s.hide_gesture(front_view(), kRight));
            dcc::SurfaceBrush paint;
            paint.mode = dcc::SurfaceBrushMode::face_set;
            paint.radius = 0.3F;
            stroke(s, paint, {{-1.F, 0.F, 0.F}});
            require(s.undo() && s.redo());
            expected = s.surface().state_hash();
        }
        const auto recovered = dcc::SurfaceSculptSession::recover(
            dcc::make_surface_icosphere(1.F, 4), path);
        require(recovered.surface().state_hash() == expected);
        require(recovered.surface().hidden_count() > 0);
        dcc::test::remove_scratch(path);
    }

    std::cout << "surface regions tests passed\n";
}
