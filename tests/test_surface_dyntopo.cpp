// Dynamic topology under heavy strokes, measured: every brush, forward and
// inverted, many passes at high strength, and afterwards the mesh is still a
// closed manifold with no folds and no sliver under kSurfaceMinAngleDeg.
// Detail follows the brush -- relative detail scales with its radius, constant
// detail does not -- and nothing outside the strokes changes at all.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("surface dyntopo test failed at line " +
                                 std::to_string(where.line()));
}
float distance(dcc::Vec3 a, dcc::Vec3 b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) +
                     (a.z - b.z) * (a.z - b.z));
}
void arc(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &b, float z,
         float from, float to) {
    s.begin();
    const float ring = std::sqrt(std::max(0.0F, 1.0F - z * z));
    for (float a = from; a <= to; a += 0.02F) {
        const dcc::Vec3 outside{2.5F * ring * std::cos(a),
                                2.5F * ring * std::sin(a), 2.5F * z};
        if (const auto hit =
                s.stroke_point(outside, {-outside.x, -outside.y, -outside.z}))
            (void)s.dab(hit->point, b);
    }
    s.finish();
}
bool sound(const dcc::SurfaceSculptSession &s, const char *what) {
    const auto q = s.surface().quality();
    const auto v = static_cast<long long>(q.vertices),
               f = static_cast<long long>(q.triangles);
    const bool ok = q.manifold() && q.boundary_edges == 0 && q.folded == 0 &&
                    q.below_floor == 0 && v - f / 2 == 2;
    std::cout << "  " << what << ": " << q.triangles
              << " triangles, min angle " << q.min_angle_deg << ", folded "
              << q.folded << ", slivers " << q.below_floor
              << (ok ? "" : "  <-- unsound") << "\n";
    return ok;
}
// Mean and extremes of the edges whose both ends lie within `within` of the
// stroke's centre line (the great circle at latitude z, longitudes from..to).
struct EdgeStats {
    float mean{}, shortest{1e9F}, longest{};
    std::size_t count{};
};
EdgeStats edges_near(const dcc::SurfaceMesh &m, float z, float from, float to,
                     float within) {
    EdgeStats out;
    const auto near = [&](dcc::Vec3 p) {
        const float len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
        const float lat =
            std::asin(std::clamp(p.z / std::max(len, 1e-6F), -1.F, 1.F));
        float lon = std::atan2(p.y, p.x);
        if (lon < from - 0.1F)
            lon += 6.2831853F;
        return std::abs(lat - std::asin(z)) < within && lon > from + 0.2F &&
               lon < to - 0.2F;
    };
    double sum = 0.0;
    for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t) {
        if (!m.triangle_alive(t))
            continue;
        const auto tri = m.triangle(t);
        for (int k = 0; k < 3; ++k) {
            const auto a = tri[static_cast<std::size_t>(k)],
                       b = tri[static_cast<std::size_t>((k + 1) % 3)];
            if (a > b)
                continue; // each interior edge once
            const auto pa = m.position(a), pb = m.position(b);
            if (!near(pa) || !near(pb))
                continue;
            const float l = distance(pa, pb);
            sum += l;
            out.shortest = std::min(out.shortest, l);
            out.longest = std::max(out.longest, l);
            ++out.count;
        }
    }
    out.mean = out.count
                   ? static_cast<float>(sum / static_cast<double>(out.count))
                   : 0.F;
    return out;
}
} // namespace

int main() {
    std::cout << std::unitbuf;
    using dcc::SurfaceBrushMode;
    const auto sphere = dcc::make_surface_icosphere(
        1.0F, 4); // 5120 triangles, edges about 0.075

    // --- heavy strokes, every brush
    // -----------------------------------------------------
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
        const SurfaceBrushMode modes[]{
            SurfaceBrushMode::draw,        SurfaceBrushMode::clay,
            SurfaceBrushMode::clay_strips, SurfaceBrushMode::smooth,
            SurfaceBrushMode::flatten,     SurfaceBrushMode::inflate,
            SurfaceBrushMode::crease};
        float z = -0.7F;
        for (const auto mode : modes)
            for (const bool invert : {false, true}) {
                dcc::SurfaceBrush b;
                b.mode = mode;
                b.invert = invert;
                b.radius = 0.25F;
                b.strength = 0.8F;
                const auto started = std::chrono::steady_clock::now();
                for (int pass = 0; pass < 3; ++pass)
                    arc(s, b, z, 0.0F, 2.5F);
                const auto q = s.surface().quality();
                std::cout << "    "
                          << dcc::kSurfaceBrushNames[static_cast<int>(mode)]
                          << (invert ? " inverted" : "") << ": " << q.triangles
                          << " triangles, folded " << q.folded << ", slivers "
                          << q.below_floor << ", min angle " << q.min_angle_deg
                          << ", "
                          << std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - started)
                                 .count()
                          << " s\n";
                z += 0.1F;
                if (z > 0.75F)
                    z = -0.7F;
            }
        require(sound(s, "after every brush, three strong passes each"));
        // Snake hook pulls three limbs; grab drags a region sideways.
        dcc::SurfaceBrush hook;
        hook.mode = SurfaceBrushMode::snake_hook;
        hook.radius = 0.2F;
        for (int limb = 0; limb < 3; ++limb) {
            const float a = 2.1F * static_cast<float>(limb);
            const dcc::Vec3 root{std::cos(a) * 0.8F, std::sin(a) * 0.8F, 0.6F};
            const auto hit = s.hit({root.x * 3, root.y * 3, root.z * 3},
                                   {-root.x, -root.y, -root.z});
            require(hit.has_value());
            s.begin();
            (void)s.dab(hit->point, hook);
            for (int i = 1; i <= 30; ++i) {
                const float t = 0.03F * static_cast<float>(i);
                (void)s.dab({hit->point.x * (1 + t), hit->point.y * (1 + t),
                             hit->point.z + 0.5F * t * t},
                            hook);
            }
            s.finish();
            require(sound(s, "after snake hook limb"));
        }
        dcc::SurfaceBrush grab;
        grab.mode = SurfaceBrushMode::grab;
        grab.radius = 0.4F;
        s.begin();
        const auto hold = s.stroke_point({0, -3, 0}, {0, 1, 0});
        require(hold.has_value());
        (void)s.dab(hold->point, grab);
        require(sound(s, "after capturing grab"));
        for (int i = 1; i <= 10; ++i)
            (void)s.dab({hold->point.x + 0.02F * static_cast<float>(i),
                         hold->point.y, hold->point.z},
                        grab);
        s.finish();
        require(sound(s, "after moving grab"));
        // A few more strokes over the pulled limbs, where the triangles are
        // most stretched.
        dcc::SurfaceBrush draw;
        draw.radius = 0.3F;
        draw.strength = 0.8F;
        for (int pass = 0; pass < 3; ++pass)
            arc(s, draw, 0.6F, 0.0F, 6.2F);
        require(sound(s, "after snake hook, grab and strokes over them"));
    }

    // --- relative detail follows the brush's radius
    // --------------------------------------------
    {
        const auto measure = [&](float radius, dcc::DetailSettings detail) {
            auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
            s.detail() = detail;
            dcc::SurfaceBrush b;
            b.radius = radius;
            b.strength = 0.2F;
            for (int pass = 0; pass < 4; ++pass)
                arc(s, b, 0.0F, 0.0F, 2.0F);
            require(sound(s, "detail"));
            return edges_near(s.surface(), 0.0F, 0.0F, 2.0F, 0.5F * radius);
        };
        dcc::DetailSettings relative;
        require(relative.relative == 0.5F);
        const auto small = measure(0.15F, relative);
        const auto large = measure(0.3F, relative);
        const float want_small = relative.edge_length(0.15F),
                    want_large = relative.edge_length(0.3F);
        std::cout << "  relative detail: r 0.15 edges " << small.shortest
                  << ".." << small.longest << " mean " << small.mean
                  << " (detail " << want_small << "); r 0.3 edges "
                  << large.shortest << ".." << large.longest << " mean "
                  << large.mean << " (detail " << want_large << ")\n";
        // Refinement leaves every edge in the brush within detail; the dab's
        // own displacement, which comes after, stretches some a little further
        // until the next dab refines them again.
        require(small.longest <= want_small * 1.05F &&
                large.longest <= want_large * 1.05F);
        require(small.mean > 0.5F * want_small &&
                large.mean > 0.5F * want_large);
        require(large.mean > 1.6F * small.mean &&
                large.mean < 2.5F * small.mean);
        dcc::DetailSettings constant;
        constant.mode = dcc::DetailMode::constant;
        constant.constant = 0.03F;
        const auto c_small = measure(0.15F, constant);
        const auto c_large = measure(0.3F, constant);
        std::cout << "  constant detail 0.03: r 0.15 mean " << c_small.mean
                  << ", r 0.3 mean " << c_large.mean << "\n";
        require(c_small.longest <= 0.03F * 1.05F &&
                c_large.longest <= 0.03F * 1.05F);
        require(std::abs(c_large.mean - c_small.mean) < 0.15F * c_small.mean);
        // Screen: pixels times the world size of a pixel, whatever the
        // brush; twice the zoom, half the edge.
        dcc::DetailSettings screen;
        screen.mode = dcc::DetailMode::screen;
        screen.pixels = 12.F;
        screen.world_per_pixel = 0.0025F;
        require(std::abs(screen.edge_length(0.15F) - 0.03F) < 1e-6F &&
                std::abs(screen.edge_length(0.3F) - 0.03F) < 1e-6F);
        screen.world_per_pixel = 0.00125F;
        require(std::abs(screen.edge_length(0.3F) - 0.015F) < 1e-6F);
        const auto s_measure = measure(0.3F, screen);
        require(s_measure.longest <= 0.015F * 1.05F);
        // Unset (no view supplied yet): no topology change.
        screen.world_per_pixel = 0.F;
        require(screen.edge_length(0.3F) == 0.F);
        // Off: the triangles stay what they were.
        dcc::DetailSettings off;
        off.mode = dcc::DetailMode::off;
        auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
        s.detail() = off;
        dcc::SurfaceBrush b;
        b.radius = 0.3F;
        arc(s, b, 0.0F, 0.0F, 2.0F);
        require(s.surface().triangle_count() == sphere.indices.size() / 3);
    }

    // --- only inside the brush
    // -----------------------------------------------------------------
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(sphere);
        const auto &m = s.surface();
        std::vector<dcc::Vec3> before;
        for (std::uint32_t v = 0; v < m.vertex_capacity(); ++v)
            before.push_back(m.position(v));
        std::vector<std::array<std::uint32_t, 3>> tris;
        for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t)
            tris.push_back(m.triangle(t));
        dcc::SurfaceBrush b;
        b.radius = 0.2F;
        arc(s, b, 0.0F, 0.0F, 1.0F);
        // The stroke's reach: its path, widened by the radius and one of the
        // original edges (a split edge's far end can lie that far out).
        const auto touched = [&](dcc::Vec3 p) {
            for (float a = 0.0F; a <= 1.0F; a += 0.02F)
                if (distance(p, {std::cos(a), std::sin(a), 0.0F}) <
                    0.2F + 0.1F)
                    return true;
            return false;
        };
        std::size_t kept = 0;
        for (std::uint32_t v = 0; v < before.size(); ++v) {
            if (touched(before[v]))
                continue;
            require(m.vertex_alive(v) && m.position(v) == before[v]);
            ++kept;
        }
        for (std::uint32_t t = 0; t < tris.size(); ++t) {
            bool far = true;
            for (const auto v : tris[t])
                far = far && !touched(before[v]);
            if (far)
                require(m.triangle_alive(t) && m.triangle(t) == tris[t]);
        }
        require(kept > before.size() / 2);
    }
    std::cout << "surface dyntopo tests passed\n";
}
