// Radial symmetry on the surface sculpt: a dab lands once per turn around
// the chosen axis, combines with the mirror axes, and grab carries each copy
// along the correspondingly turned direction.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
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
        throw std::runtime_error("surface symmetry test failed at line " +
                                 std::to_string(where.line()));
}

struct Moves {
    std::vector<dcc::Vec3> before, after;
    std::vector<std::uint8_t> alive;
};

// One stroke through `points`, dynamic topology off so vertex ids hold.
Moves stroke(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &brush,
             const std::vector<dcc::Vec3> &points) {
    const auto &mesh = s.surface();
    Moves m;
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v)
        m.before.push_back(mesh.position(v));
    s.begin();
    for (const auto p : points)
        static_cast<void>(s.dab(p, brush, 1.F));
    s.finish();
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
        m.after.push_back(mesh.position(v));
        m.alive.push_back(mesh.vertex_alive(v) ? 1U : 0U);
    }
    return m;
}

// The mean move of vertices that started within `r` of `at`.
dcc::Vec3 mean_move(const Moves &m, dcc::Vec3 at, float r) {
    dcc::Vec3 sum{};
    int count = 0;
    for (std::size_t v = 0; v < m.before.size(); ++v) {
        if (m.alive[v] == 0U)
            continue;
        const auto p = m.before[v];
        if (std::hypot(p.x - at.x, p.y - at.y, p.z - at.z) > r)
            continue;
        const auto q = m.after[v];
        sum = {sum.x + q.x - p.x, sum.y + q.y - p.y, sum.z + q.z - p.z};
        ++count;
    }
    require(count > 0);
    return {sum.x / static_cast<float>(count),
            sum.y / static_cast<float>(count),
            sum.z / static_cast<float>(count)};
}

float length(dcc::Vec3 v) { return std::hypot(v.x, v.y, v.z); }

dcc::SurfaceSculptSession sphere() {
    auto s = dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.F, 4));
    s.detail().mode = dcc::DetailMode::off;
    return s;
}

} // namespace

namespace {
void run();
} // namespace

int main() {
    try {
        run();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "surface symmetry tests passed\n";
}

namespace {
void run() {
    // Four turns about z: a dab at +x lands at +y, -x and -y as well, and
    // nowhere between them.
    {
        dcc::SurfaceBrush brush;
        brush.radius = 0.25F;
        brush.radial_count = 4;
        brush.radial_axis = 2;
        auto s = sphere();
        const auto m = stroke(s, brush, {{1.F, 0.F, 0.F}});
        const float first = length(mean_move(m, {1.F, 0.F, 0.F}, 0.1F));
        require(first > 0.F);
        for (const dcc::Vec3 at :
             {dcc::Vec3{0.F, 1.F, 0.F}, dcc::Vec3{-1.F, 0.F, 0.F},
              dcc::Vec3{0.F, -1.F, 0.F}})
            require(std::abs(length(mean_move(m, at, 0.1F)) - first) <
                    0.25F * first);
        const float half = std::numbers::sqrt2_v<float> * 0.5F;
        require(length(mean_move(m, {half, half, 0.F}, 0.1F)) == 0.F);
    }

    // Three turns about y, mirrored in y: six dabs.
    {
        dcc::SurfaceBrush brush;
        brush.radius = 0.2F;
        brush.radial_count = 3;
        brush.radial_axis = 1;
        brush.symmetry_y = true;
        auto s = sphere();
        const float c = std::sqrt(0.75F);
        const auto m = stroke(s, brush, {{0.F, 0.5F, c}});
        const float first = length(mean_move(m, {0.F, 0.5F, c}, 0.1F));
        require(first > 0.F);
        for (const float y : {0.5F, -0.5F})
            for (int turn = 0; turn < 3; ++turn) {
                const float a = 2.F * std::numbers::pi_v<float> *
                                static_cast<float>(turn) / 3.F;
                const dcc::Vec3 at{c * std::sin(a), y, c * std::cos(a)};
                require(std::abs(length(mean_move(m, at, 0.1F)) - first) <
                        0.25F * first);
            }
    }

    // Grab with two turns about z: pulling +x at +x pulls -x at -x.
    {
        dcc::SurfaceBrush brush;
        brush.mode = dcc::SurfaceBrushMode::grab;
        brush.radius = 0.3F;
        brush.radial_count = 2;
        auto s = sphere();
        const auto m = stroke(s, brush, {{1.F, 0.F, 0.F}, {1.2F, 0.F, 0.F}});
        const auto here = mean_move(m, {1.F, 0.F, 0.F}, 0.1F);
        const auto there = mean_move(m, {-1.F, 0.F, 0.F}, 0.1F);
        require(here.x > 0.05F && there.x < -0.05F);
        require(std::abs(here.x + there.x) < 0.1F * here.x);
    }

    // Grab, Rotate and Elastic Deform across the X mirror plane: when the
    // brush's reach crosses the plane (Elastic reaches four radii), the
    // result must still be a mirror image, and vertices on the plane must
    // stay on it. The icosphere is itself symmetric across x = 0.
    for (const auto mode :
         {dcc::SurfaceBrushMode::grab, dcc::SurfaceBrushMode::rotate,
          dcc::SurfaceBrushMode::elastic}) {
        dcc::SurfaceBrush brush;
        brush.mode = mode;
        brush.radius = mode == dcc::SurfaceBrushMode::elastic ? 0.15F : 0.35F;
        brush.symmetry_x = true;
        auto s = sphere();
        const float x = 0.2F, z = std::sqrt(1.F - x * x);
        // Rotate turns from the direction the pointer first leaves in, so
        // its stroke has to change direction to turn anything.
        const auto m =
            mode == dcc::SurfaceBrushMode::rotate
                ? stroke(s, brush,
                         {{x, 0.F, z}, {x, 0.1F, z}, {x + 0.1F, 0.05F, z}})
                : stroke(s, brush,
                         {{x, 0.F, z},
                          {x + 0.05F, 0.1F, z},
                          {x + 0.1F, 0.2F, z}});
        float worst = 0.F, plane = 0.F, moved = 0.F;
        for (std::size_t v = 0; v < m.before.size(); ++v) {
            if (m.alive[v] == 0U)
                continue;
            const auto p = m.before[v];
            moved =
                std::max(moved, length({m.after[v].x - p.x, m.after[v].y - p.y,
                                        m.after[v].z - p.z}));
            if (std::abs(p.x) < 1e-6F)
                plane = std::max(plane, std::abs(m.after[v].x));
            for (std::size_t w = 0; w < m.before.size(); ++w) {
                const auto q = m.before[w];
                if (m.alive[w] == 0U ||
                    length({q.x + p.x, q.y - p.y, q.z - p.z}) > 1e-5F)
                    continue;
                const auto a = m.after[v], b = m.after[w];
                worst =
                    std::max(worst, length({a.x + b.x, a.y - b.y, a.z - b.z}));
            }
        }
        require(moved > 0.02F);
        if (worst > 1e-4F || plane > 1e-4F)
            std::cerr << "mode " << static_cast<int>(mode) << ": mirror error "
                      << worst << ", off-plane " << plane << ", largest move "
                      << moved << '\n';
        require(worst < 1e-4F);
        require(plane < 1e-4F);
    }

    // An off-centre object mirrors about its own origin: the same sphere
    // moved to x = 0.7, with the brush given that frame, must come out a
    // mirror image about x = 0.7 (it once mirrored about world x = 0, off
    // the object).
    for (const auto mode :
         {dcc::SurfaceBrushMode::draw, dcc::SurfaceBrushMode::grab}) {
        constexpr float shift = 0.7F;
        auto mesh = dcc::make_surface_icosphere(1.F, 4);
        for (auto &v : mesh.vertices)
            v.position.x += shift;
        auto s = dcc::SurfaceSculptSession::from_mesh(mesh);
        s.detail().mode = dcc::DetailMode::off;
        dcc::SurfaceBrush brush;
        brush.mode = mode;
        brush.radius = 0.3F;
        brush.symmetry_x = true;
        brush.symmetry_frame.origin = {shift, 0.F, 0.F};
        const float x = 0.5F, z = std::sqrt(1.F - x * x);
        const auto m = stroke(s, brush,
                              {{shift + x, 0.F, z},
                               {shift + x, 0.1F, z},
                               {shift + x + 0.05F, 0.2F, z}});
        float worst = 0.F, moved = 0.F;
        for (std::size_t v = 0; v < m.before.size(); ++v) {
            const auto p = m.before[v];
            moved =
                std::max(moved, length({m.after[v].x - p.x, m.after[v].y - p.y,
                                        m.after[v].z - p.z}));
            for (std::size_t w = 0; w < m.before.size(); ++w) {
                const auto q = m.before[w];
                if (length({(q.x - shift) + (p.x - shift), q.y - p.y,
                            q.z - p.z}) > 1e-5F)
                    continue;
                const auto a = m.after[v], b = m.after[w];
                worst = std::max(worst, length({(a.x - shift) + (b.x - shift),
                                                a.y - b.y, a.z - b.z}));
            }
        }
        require(moved > 0.01F);
        if (worst > 1e-4F)
            std::cerr << "offset mode " << static_cast<int>(mode)
                      << ": mirror error " << worst << '\n';
        require(worst < 1e-4F);
    }

    // One turn is no symmetry at all: the same state as the plain brush.
    {
        dcc::SurfaceBrush plain;
        plain.radius = 0.25F;
        auto a = sphere();
        static_cast<void>(stroke(a, plain, {{1.F, 0.F, 0.F}}));
        auto one = plain;
        one.radial_count = 1;
        one.radial_axis = 0;
        auto b = sphere();
        static_cast<void>(stroke(b, one, {{1.F, 0.F, 0.F}}));
        require(a.surface().state_hash() == b.surface().state_hash());
    }

    // Symmetrize: a bump raised on +x only comes out on both sides; the
    // result is closed and manifold, every vertex has its mirror, and undo
    // restores the lopsided surface.
    {
        auto s = sphere();
        dcc::SurfaceBrush brush;
        brush.radius = 0.4F;
        static_cast<void>(stroke(s, brush, {{1.F, 0.F, 0.F}}));
        const auto lopsided = s.surface().state_hash();
        require(s.symmetrize(0, true));
        const auto &mesh = s.surface();
        const auto quality = mesh.quality();
        require(quality.manifold() && quality.boundary_edges == 0);
        std::size_t checked = 0;
        for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
            if (!mesh.vertex_alive(v))
                continue;
            const auto p = mesh.position(v);
            const auto twin = mesh.nearest_vertex({-p.x, p.y, p.z}, 1e-3F);
            require(twin != dcc::SurfaceMesh::npos);
            const auto q = mesh.position(twin);
            require(std::hypot(q.x + p.x, q.y - p.y, q.z - p.z) < 1e-5F);
            ++checked;
        }
        require(checked == mesh.vertex_count());
        const auto box = mesh.bounds();
        require(box && std::abs(box->first.x + box->second.x) < 1e-5F);
        require(box->second.x > 1.005F);
        require(s.undo() && s.surface().state_hash() == lopsided);
    }

    // A sphere off to one side: the plane cuts it, and the kept cap closes
    // against its own mirror.
    {
        auto moved = dcc::make_surface_icosphere(1.F, 3);
        for (auto &vertex : moved.vertices)
            vertex.position.y += 0.3F;
        const auto both = dcc::symmetrized_mesh(moved, 1, true);
        require(both.has_value());
        const auto mesh = dcc::SurfaceMesh::from_mesh(*both);
        const auto quality = mesh.quality();
        require(quality.manifold() && quality.boundary_edges == 0);
        const auto box = mesh.bounds();
        require(box && std::abs(box->second.y - 1.3F) < 1e-4F &&
                std::abs(box->first.y + 1.3F) < 1e-4F);
        // From the other side, only the part below y = 0 survives: a
        // cap 0.7 deep, mirrored.
        const auto small = dcc::symmetrized_mesh(moved, 1, false);
        require(small.has_value());
        const auto cap = dcc::SurfaceMesh::from_mesh(*small).bounds();
        require(cap && std::abs(cap->second.y - 0.7F) < 1e-4F);
    }

    // Nothing on the kept side: no mesh, and the session refuses.
    {
        auto right = dcc::make_surface_icosphere(0.5F, 2);
        for (auto &vertex : right.vertices)
            vertex.position.x += 2.F;
        require(!dcc::symmetrized_mesh(right, 0, false).has_value());
        auto s = dcc::SurfaceSculptSession::from_mesh(right);
        require(!s.symmetrize(0, false) && !s.can_undo());
        require(!dcc::symmetrized_mesh(right, 3, true).has_value());
    }

    // Detail flood fill brings every edge of the surface to the detail
    // size, as one undo record; with parts hidden it refuses.
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.F, 2));
        const auto coarse = s.surface().state_hash();
        const auto before = s.surface().triangle_count();
        require(s.flood_fill_detail(0.1F));
        const auto &mesh = s.surface();
        require(mesh.triangle_count() > 4 * before);
        require(mesh.quality().manifold() &&
                mesh.quality().boundary_edges == 0);
        float longest = 0.F;
        for (std::uint32_t t = 0; t < mesh.triangle_capacity(); ++t) {
            if (!mesh.triangle_alive(t))
                continue;
            const auto v = mesh.triangle(t);
            for (int k = 0; k < 3; ++k) {
                const auto a = mesh.position(v[static_cast<std::size_t>(k)]);
                const auto b =
                    mesh.position(v[static_cast<std::size_t>((k + 1) % 3)]);
                longest = std::max(
                    longest, std::hypot(a.x - b.x, a.y - b.y, a.z - b.z));
            }
        }
        require(longest <= 0.1F);
        require(!s.flood_fill_detail(0.1F));
        require(s.undo() && mesh.state_hash() == coarse);
        const auto projection = dcc::sculpt_ortho_xy(-1.1F, 1.1F, -1.1F, 1.1F);
        using Point = dcc::SurfaceSculptSession::MaskGesturePoint;
        const std::vector<Point> right{
            {0.5F, 0.F}, {1.F, 0.F}, {1.F, 1.F}, {0.5F, 1.F}};
        require(s.hide_gesture(projection, right));
        require(!s.flood_fill_detail(0.1F));
    }
}
} // namespace
