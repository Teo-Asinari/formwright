// Auto-masking beyond connected topology: cavity strokes act in hollows and
// spare peaks (inverted, the reverse), boundary holds an open edge still,
// front faces spares what faces away from the view, and occlusion spares
// what the view cannot see.
#include "dcc/surface_sculpt.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface auto-mask test failed at line " +
                                 std::to_string(where.line()));
}

// How far each vertex moved in one dab, by vertex id. Dynamic topology is
// off, so ids stay put.
std::vector<float> dab_moves(dcc::SurfaceSculptSession &s, dcc::Vec3 at,
                             const dcc::SurfaceBrush &brush) {
    const auto &mesh = s.surface();
    std::vector<dcc::Vec3> before(mesh.vertex_capacity());
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
        before[v] = mesh.position(v);
    s.begin();
    // False when every vertex was masked out, which is a result too.
    static_cast<void>(s.dab(at, brush, 1.F));
    s.finish();
    std::vector<float> moved(mesh.vertex_capacity(), 0.F);
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
        if (!mesh.vertex_alive(v))
            continue;
        const auto p = mesh.position(v);
        const auto q = before[v];
        moved[v] = std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
    }
    return moved;
}

dcc::SurfaceSculptSession session(const dcc::Mesh &mesh) {
    auto s = dcc::SurfaceSculptSession::from_mesh(mesh);
    s.detail().mode = dcc::DetailMode::off;
    return s;
}

dcc::SurfaceBrush draw(float radius) {
    dcc::SurfaceBrush b;
    b.mode = dcc::SurfaceBrushMode::draw;
    b.radius = radius;
    b.strength = 0.5F;
    b.falloff = dcc::SculptFalloff::constant;
    return b;
}

// A sheet in ridges: z = 0.1 cos(2 pi x), peaks at x = 0 and troughs at
// x = +-0.5.
dcc::Mesh ridged_sheet() {
    auto mesh = dcc::make_surface_sheet(1.F, 1.F, 0.04F);
    for (auto &vertex : mesh.vertices)
        vertex.position.z = 0.1F * std::cos(2.F * std::numbers::pi_v<float> *
                                            vertex.position.x);
    return mesh;
}

// The largest move among vertices within `radius` of (x, y) in the plane.
float peak_move(const dcc::SurfaceSculptSession &s,
                const std::vector<float> &moved, float x, float y,
                float radius) {
    float most = 0.F;
    for (std::uint32_t v = 0; v < moved.size(); ++v) {
        if (!s.surface().vertex_alive(v))
            continue;
        const auto p = s.surface().position(v);
        if (std::hypot(p.x - x, p.y - y) < radius)
            most = std::max(most, moved[v]);
    }
    return most;
}

} // namespace

int main() {
    // Cavity: a brush spanning a peak and a trough moves the trough more;
    // inverted, the peak.
    {
        auto brush = draw(0.35F);
        brush.auto_mask_cavity = true;
        auto s = session(ridged_sheet());
        const auto moved = dab_moves(s, {0.25F, 0.F, 0.F}, brush);
        const float peak = peak_move(s, moved, 0.F, 0.F, 0.05F);
        const float trough = peak_move(s, moved, 0.5F, 0.F, 0.05F);
        require(trough > 2.F * peak);
        brush.auto_mask_cavity_invert = true;
        auto t = session(ridged_sheet());
        const auto inverted = dab_moves(t, {0.25F, 0.F, 0.F}, brush);
        require(peak_move(t, inverted, 0.F, 0.F, 0.05F) >
                2.F * peak_move(t, inverted, 0.5F, 0.F, 0.05F));
    }

    // Boundary: a dab over the sheet's edge leaves the edge where it was.
    {
        auto brush = draw(0.3F);
        auto free = session(dcc::make_surface_sheet(1.F, 1.F, 0.05F));
        const auto loose = dab_moves(free, {1.F, 0.F, 0.F}, brush);
        brush.auto_mask_boundary = true;
        auto held = session(dcc::make_surface_sheet(1.F, 1.F, 0.05F));
        const auto kept = dab_moves(held, {1.F, 0.F, 0.F}, brush);
        std::size_t edge = 0, inside = 0;
        for (std::uint32_t v = 0; v < kept.size(); ++v) {
            if (!held.surface().vertex_alive(v))
                continue;
            if (held.surface().on_boundary(v)) {
                require(kept[v] == 0.F);
                edge += loose[v] > 0.F ? 1U : 0U;
            } else {
                inside += kept[v] > 0.F ? 1U : 0U;
            }
        }
        require(edge > 0 && inside > 0);
    }

    // Front faces: a brush larger than the sphere, seen from +z, moves the
    // near side only. Without a view there is nothing to judge by.
    {
        auto brush = draw(3.F);
        brush.auto_mask_front_faces = true;
        auto s = session(dcc::make_surface_icosphere(1.F, 3));
        s.set_view_direction(dcc::Vec3{0.F, 0.F, -1.F});
        // Facing as the dab found it; the dab itself turns some normals.
        std::vector<float> facing(s.surface().vertex_capacity());
        for (std::uint32_t v = 0; v < facing.size(); ++v)
            facing[v] = s.surface().normal(v).z;
        const auto moved = dab_moves(s, {0.F, 0.F, 1.F}, brush);
        std::size_t front = 0;
        for (std::uint32_t v = 0; v < moved.size(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            if (facing[v] < 0.F)
                require(moved[v] == 0.F);
            front += facing[v] > 0.5F && moved[v] > 0.F;
        }
        require(front > 0);
        auto blind = session(dcc::make_surface_icosphere(1.F, 3));
        blind.set_view_direction(dcc::Vec3{0.F, 0.F, -1.F});
        blind.set_view_direction(std::nullopt);
        const auto all = dab_moves(blind, {0.F, 0.F, 1.F}, brush);
        std::size_t back = 0;
        for (std::uint32_t v = 0; v < all.size(); ++v)
            back += blind.surface().vertex_alive(v) &&
                    blind.surface().normal(v).z < -0.5F && all[v] > 0.F;
        require(back > 0);
    }

    // Occlusion: two sheets, one above the other, seen from above. A dab on
    // the lower sheet moves it only when nothing checks what is in front.
    {
        auto upper = dcc::make_surface_sheet(1.F, 1.F, 0.1F);
        auto lower = dcc::make_surface_sheet(1.F, 1.F, 0.1F);
        dcc::Mesh both{dcc::MeshId{1}, "two sheets"};
        both.vertices = upper.vertices;
        for (auto vertex : lower.vertices) {
            vertex.position.z -= 0.5F;
            both.vertices.push_back(vertex);
        }
        both.indices = upper.indices;
        const auto offset = static_cast<std::uint32_t>(upper.vertices.size());
        for (const auto index : lower.indices)
            both.indices.push_back(index + offset);
        auto brush = draw(0.3F);
        brush.auto_mask_front_faces = true;
        auto seen = session(both);
        seen.set_view_direction(dcc::Vec3{0.F, 0.F, -1.F});
        const auto moved = dab_moves(seen, {0.F, 0.F, -0.5F}, brush);
        require(peak_move(seen, moved, 0.F, 0.F, 0.2F) > 0.F);
        brush.auto_mask_occlusion = true;
        auto hidden = session(both);
        hidden.set_view_direction(dcc::Vec3{0.F, 0.F, -1.F});
        const auto none = dab_moves(hidden, {0.F, 0.F, -0.5F}, brush);
        for (const float m : none)
            require(m == 0.F);
    }

    std::cout << "surface auto-mask tests passed\n";
}
