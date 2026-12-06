// The deformation brushes: Nudge and Thumb push along the stroke, Rotate
// turns what it holds as the pointer circles, Elastic Deform pulls like an
// elastic solid, Relax evens the mesh without changing its shape, and
// Multiplane Scrape cuts a ridge.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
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
        throw std::runtime_error("surface deform test failed at line " +
                                 std::to_string(where.line()));
}

struct Stroke {
    std::vector<dcc::Vec3> before;
    const dcc::SurfaceMesh *mesh{};
    [[nodiscard]] dcc::Vec3 moved(std::uint32_t v) const {
        const auto p = mesh->position(v);
        return {p.x - before[v].x, p.y - before[v].y, p.z - before[v].z};
    }
};

Stroke stroke(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &brush,
              const std::vector<dcc::Vec3> &points) {
    Stroke out;
    out.mesh = &s.surface();
    for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v)
        out.before.push_back(s.surface().position(v));
    s.begin();
    for (const auto p : points)
        static_cast<void>(s.dab(p, brush, 1.F));
    s.finish();
    return out;
}

dcc::SurfaceSculptSession sheet() {
    auto s = dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_sheet(1.F, 1.F, 0.04F));
    s.detail().mode = dcc::DetailMode::off;
    return s;
}

float length(dcc::Vec3 v) { return std::hypot(v.x, v.y, v.z); }

// Points along x from -0.3 to 0.3 on the sheet, a stroke's worth.
std::vector<dcc::Vec3> along_x() {
    std::vector<dcc::Vec3> points;
    for (int i = 0; i <= 30; ++i)
        points.push_back({-0.3F + 0.02F * static_cast<float>(i), 0.F, 0.F});
    return points;
}

} // namespace

int main() {
    // A brush inside a coarse triangle still captures a distributed grip.
    // Refinement belongs to the stroke's undo record and happens before the
    // grip is captured, so subsequent pointer events cannot retire its IDs.
    for (const auto mode :
         {dcc::SurfaceBrushMode::grab, dcc::SurfaceBrushMode::elastic}) {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_sheet(2.F, 2.F, 1.F));
        const auto original = s.mesh();
        dcc::SurfaceBrush b;
        b.mode = mode;
        b.radius = 0.15F;
        s.begin();
        (void)s.dab({0.3F, 0.2F, 0.F}, b);
        const auto captured = s.surface().vertex_count();
        require(captured > original.vertices.size());
        require(s.dab({0.3F, 0.2F, 0.04F}, b));
        require(s.last_effect().vertices > 12);
        require(s.surface().vertex_count() == captured);
        s.finish();
        require(s.undo());
        require(s.surface().vertex_count() == original.vertices.size());
        require(s.redo());
        require(s.surface().vertex_count() == captured);
    }
    // Nudge pushes along the stroke and stays in the surface; inverted, the
    // other way.
    for (const bool invert : {false, true}) {
        auto s = sheet();
        dcc::SurfaceBrush nudge;
        nudge.mode = dcc::SurfaceBrushMode::nudge;
        nudge.radius = 0.2F;
        nudge.invert = invert;
        const auto m = stroke(s, nudge, along_x());
        double dx = 0, dz = 0;
        for (std::uint32_t v = 0; v < m.before.size(); ++v) {
            dx += m.moved(v).x;
            dz += std::abs(m.moved(v).z);
        }
        require(invert ? dx < -0.01 : dx > 0.01);
        require(dz < 1e-4);
    }

    // Thumb pushes along the stroke too, and flattens: across a bumpy
    // sheet it leaves the bumps lower.
    {
        auto bumpy = dcc::make_surface_sheet(1.F, 1.F, 0.04F);
        for (auto &vertex : bumpy.vertices)
            vertex.position.z = 0.02F * std::sin(40.F * vertex.position.y);
        auto s = dcc::SurfaceSculptSession::from_mesh(bumpy);
        s.detail().mode = dcc::DetailMode::off;
        dcc::SurfaceBrush thumb;
        thumb.mode = dcc::SurfaceBrushMode::thumb;
        thumb.radius = 0.2F;
        const auto m = stroke(s, thumb, along_x());
        double dx = 0, before = 0, after = 0;
        for (std::uint32_t v = 0; v < m.before.size(); ++v) {
            if (std::hypot(m.before[v].x, m.before[v].y) > 0.1F)
                continue;
            dx += m.moved(v).x;
            before += std::abs(m.before[v].z);
            after += std::abs(s.surface().position(v).z);
        }
        require(dx > 0.0 && after < 0.8 * before);
    }

    // Rotate: the pointer leaves the centre along +x, then circles 30
    // degrees toward +y; near the centre, where the falloff is full, the
    // surface turns the same 30 degrees about the sheet's +z normal.
    {
        auto s = sheet();
        dcc::SurfaceBrush rotate;
        rotate.mode = dcc::SurfaceBrushMode::rotate;
        rotate.radius = 0.4F;
        const float c = std::cos(0.5235988F), n = std::sin(0.5235988F);
        const auto m = stroke(
            s, rotate,
            {{0.F, 0.F, 0.F}, {0.2F, 0.F, 0.F}, {0.2F * c, 0.2F * n, 0.F}});
        std::size_t checked = 0;
        for (std::uint32_t v = 0; v < m.before.size(); ++v) {
            const auto q = m.before[v];
            const float r = std::hypot(q.x, q.y);
            if (!s.surface().vertex_alive(v) || r < 0.02F || r > 0.05F)
                continue;
            const auto p = s.surface().position(v);
            const float turned =
                std::atan2(q.x * p.y - q.y * p.x, q.x * p.x + q.y * p.y);
            require(std::abs(turned - 0.5235988F) < 0.03F);
            require(std::abs(std::hypot(p.x, p.y) - r) < 1e-4F);
            ++checked;
        }
        require(checked > 0);
        // Outside the radius, nothing.
        const auto far = s.surface().nearest_vertex({0.6F, 0.F, 0.F}, 0.05F);
        require(far != dcc::SurfaceMesh::npos);
        require(length(m.moved(far)) == 0.F);
    }

    // Elastic Deform: the point pulled follows the pointer; the surface a
    // radius and a half off follows part way; beyond its reach, nothing.
    {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.F, 4));
        s.detail().mode = dcc::DetailMode::off;
        dcc::SurfaceBrush elastic;
        elastic.mode = dcc::SurfaceBrushMode::elastic;
        elastic.radius = 0.2F;
        // The vertex nearest the pull, found before it moves.
        const auto top = s.surface().nearest_vertex({0.F, 0.F, 1.F}, 0.1F);
        require(top != dcc::SurfaceMesh::npos);
        const auto m = stroke(s, elastic, {{0.F, 0.F, 1.F}, {0.F, 0.F, 1.3F}});
        require(std::abs(m.moved(top).z - 0.3F) < 0.03F);
        for (std::uint32_t v = 0; v < m.before.size(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            const auto p = m.before[v];
            const float d = std::hypot(p.x, p.y, p.z - 1.F);
            if (d > 0.8F)
                require(length(m.moved(v)) == 0.F);
            if (d > 0.28F && d < 0.32F)
                require(m.moved(v).z > 0.05F && m.moved(v).z < 0.25F);
        }
    }

    // Relax evens a jittered sheet across itself and never lifts it off.
    {
        auto jittered = dcc::make_surface_sheet(1.F, 1.F, 0.04F);
        std::uint32_t seed = 1;
        for (auto &vertex : jittered.vertices) {
            if (std::abs(vertex.position.x) > 0.9F ||
                std::abs(vertex.position.y) > 0.9F)
                continue;
            seed = seed * 1664525U + 1013904223U;
            vertex.position.x +=
                0.012F * (static_cast<float>(seed >> 8U) / 16777216.F - 0.5F);
            seed = seed * 1664525U + 1013904223U;
            vertex.position.y +=
                0.012F * (static_cast<float>(seed >> 8U) / 16777216.F - 0.5F);
        }
        auto s = dcc::SurfaceSculptSession::from_mesh(jittered);
        s.detail().mode = dcc::DetailMode::off;
        const auto spread = [&] {
            // The spread of edge lengths near the centre.
            std::vector<std::uint32_t> ring;
            double sum = 0, squares = 0;
            std::size_t count = 0;
            for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v) {
                const auto p = s.surface().position(v);
                if (!s.surface().vertex_alive(v) ||
                    std::hypot(p.x, p.y) > 0.1F)
                    continue;
                s.surface().ring(v, ring);
                for (const auto r : ring) {
                    const auto q = s.surface().position(r);
                    const double e = std::hypot(q.x - p.x, q.y - p.y);
                    sum += e;
                    squares += e * e;
                    ++count;
                }
            }
            const double mean = sum / static_cast<double>(count);
            return squares / static_cast<double>(count) - mean * mean;
        };
        const double before = spread();
        dcc::SurfaceBrush relax;
        relax.mode = dcc::SurfaceBrushMode::relax;
        relax.radius = 0.3F;
        relax.strength = 1.F;
        std::vector<dcc::Vec3> points(12, dcc::Vec3{0.F, 0.F, 0.F});
        for (std::size_t i = 0; i < points.size(); ++i)
            points[i].x = 0.001F * static_cast<float>(i);
        static_cast<void>(stroke(s, relax, points));
        require(spread() < 0.7 * before);
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v)
            if (s.surface().vertex_alive(v))
                require(s.surface().position(v).z == 0.F);
    }

    // Layer raises a fixed height and no further, however often the stroke
    // passes; inverted, it sinks the same.
    for (const bool invert : {false, true}) {
        auto s = sheet();
        dcc::SurfaceBrush layer;
        layer.mode = dcc::SurfaceBrushMode::layer_height;
        layer.radius = 0.2F;
        layer.strength = 0.25F;
        layer.invert = invert;
        auto there_and_back = along_x();
        const auto back = along_x();
        there_and_back.insert(there_and_back.end(), back.rbegin(),
                              back.rend());
        there_and_back.insert(there_and_back.end(), back.begin(), back.end());
        const auto m = stroke(s, layer, there_and_back);
        const float cap = layer.radius * layer.strength;
        float peak = 0.F;
        for (std::uint32_t v = 0; v < m.before.size(); ++v)
            peak = std::max(peak, std::abs(m.moved(v).z));
        const auto centre = s.surface().nearest_vertex({0.F, 0.F, 0.F}, 1.F);
        require(peak <= cap * 1.001F);
        require(std::abs(m.moved(centre).z) > 0.8F * cap);
        require(invert ? m.moved(centre).z < 0.F : m.moved(centre).z > 0.F);
    }

    // On a dome, Layer lifts each vertex along its own normal, so the skin
    // follows the form instead of a single plane.
    {
        auto dome = dcc::make_surface_sheet(1.F, 1.F, 0.04F);
        for (auto &vertex : dome.vertices) {
            const float x = vertex.position.x, y = vertex.position.y;
            vertex.position.z = -(x * x + y * y);
            const float len = std::hypot(2.F * x, 2.F * y, 1.F);
            vertex.normal = {2.F * x / len, 2.F * y / len, 1.F / len};
        }
        auto s = dcc::SurfaceSculptSession::from_mesh(dome);
        s.detail().mode = dcc::DetailMode::off;
        const auto probe =
            s.surface().nearest_vertex({0.42F, 0.F, -0.1764F}, 0.05F);
        require(probe != dcc::SurfaceMesh::npos);
        const auto n = s.surface().normal(probe);
        dcc::SurfaceBrush layer;
        layer.mode = dcc::SurfaceBrushMode::layer_height;
        layer.radius = 0.25F;
        std::vector<dcc::Vec3> points;
        for (int i = 0; i <= 10; ++i) {
            const float x = 0.3F + 0.01F * static_cast<float>(i);
            points.push_back({x, 0.F, -x * x});
        }
        const auto m = stroke(s, layer, points);
        const auto d = m.moved(probe);
        require(length(d) > 1e-3F);
        const float along_normal =
            (d.x * n.x + d.y * n.y + d.z * n.z) / length(d);
        require(along_normal > 0.995F);
    }

    // Clay Thumb builds clay up, more as the stroke goes on and its plane
    // leans further ahead: the late part of the stroke stands higher than
    // the early part, where plain Clay builds evenly. Inverted, it digs.
    {
        const auto growth = [&](dcc::SurfaceBrushMode mode, bool invert,
                                double &total) {
            auto s = sheet();
            dcc::SurfaceBrush brush;
            brush.mode = mode;
            brush.radius = 0.15F;
            brush.invert = invert;
            const auto early =
                s.surface().nearest_vertex({-0.15F, 0.F, 0.F}, 0.05F);
            const auto late =
                s.surface().nearest_vertex({0.15F, 0.F, 0.F}, 0.05F);
            const auto m = stroke(s, brush, along_x());
            total = 0;
            for (std::uint32_t v = 0; v < m.before.size(); ++v)
                total += m.moved(v).z;
            return m.moved(late).z - m.moved(early).z;
        };
        double thumb_total = 0, clay_total = 0, dug = 0;
        const float thumb =
            growth(dcc::SurfaceBrushMode::clay_thumb, false, thumb_total);
        const float clay =
            growth(dcc::SurfaceBrushMode::clay, false, clay_total);
        static_cast<void>(
            growth(dcc::SurfaceBrushMode::clay_thumb, true, dug));
        require(thumb_total > 0.01 && dug < -0.01);
        require(thumb > clay + 0.005F);
    }

    // Mud: noise breaks a Clay stroke into lumps. Off, nothing changes; on,
    // heights along the stroke vary where plain Clay is even, never rise
    // past plain Clay, and land the same on a second run.
    {
        const auto heights = [&](float amount) {
            auto s = sheet();
            dcc::SurfaceBrush clay;
            clay.mode = dcc::SurfaceBrushMode::clay;
            clay.radius = 0.15F;
            clay.noise = amount;
            clay.noise_scale = 0.25F;
            std::vector<std::uint32_t> line;
            for (int i = -7; i <= 7; ++i)
                line.push_back(s.surface().nearest_vertex(
                    {0.02F * static_cast<float>(i), 0.F, 0.F}, 0.03F));
            const auto m = stroke(s, clay, along_x());
            std::vector<float> z;
            for (const auto v : line)
                z.push_back(m.moved(v).z);
            return z;
        };
        const auto spread = [](const std::vector<float> &z) {
            const auto [lo, hi] = std::minmax_element(z.begin(), z.end());
            return *hi - *lo;
        };
        const auto plain = heights(0.F);
        const auto mud = heights(1.F);
        require(spread(plain) < 2e-3F);
        require(spread(mud) > 4.F * spread(plain) + 2e-3F);
        for (std::size_t i = 0; i < mud.size(); ++i)
            require(mud[i] <= plain[i] + 1e-4F);
        require(heights(1.F) == mud);
        // The weight itself: identity when off, inside 0..1, and varied.
        float lo = 1.F, hi = 0.F;
        for (int i = 0; i < 200; ++i) {
            const dcc::Vec3 p{0.037F * static_cast<float>(i), 0.3F, -0.1F};
            require(dcc::sculpt_noise_weight(p, 0.F, 0.1F) == 1.F);
            const float w = dcc::sculpt_noise_weight(p, 1.F, 0.1F);
            lo = std::min(lo, w);
            hi = std::max(hi, w);
        }
        require(lo >= 0.F && hi <= 1.F && hi - lo > 0.5F);
    }

    // Multiplane Scrape across a flat sheet leaves a ridge along the stroke:
    // the centre line standing, the sides cut down. Inverted, a valley.
    for (const bool invert : {false, true}) {
        auto s = sheet();
        dcc::SurfaceBrush scrape;
        scrape.mode = dcc::SurfaceBrushMode::multiplane_scrape;
        scrape.radius = 0.25F;
        scrape.strength = 1.F;
        scrape.invert = invert;
        // Sample vertices chosen before the stroke moves them.
        const auto at = [&](float y) {
            const auto v = s.surface().nearest_vertex({0.F, y, 0.F}, 0.05F);
            require(v != dcc::SurfaceMesh::npos);
            return v;
        };
        const std::uint32_t centre = at(0.F), left = at(-0.15F),
                            right = at(0.15F);
        static_cast<void>(stroke(s, scrape, along_x()));
        const auto height = [&](float y) {
            const auto v = y == 0.F ? centre : y < 0.F ? left : right;
            return s.surface().position(v).z;
        };
        if (!invert) {
            require(height(0.F) > height(0.15F) + 0.01F);
            require(height(0.F) > height(-0.15F) + 0.01F);
        } else {
            require(height(0.F) < height(0.15F) - 0.01F);
            require(height(0.F) < height(-0.15F) - 0.01F);
        }
    }

    // Jitter scatters dabs off the stroke's line, the same way every time;
    // random rotation turns an alpha's footprint per dab, also repeatably.
    {
        dcc::SurfaceBrush plain;
        plain.radius = 0.1F;
        auto straight = sheet();
        const auto s0 = stroke(straight, plain, along_x());
        auto scattered = plain;
        scattered.jitter = 1.F;
        auto a = sheet();
        const auto s1 = stroke(a, scattered, along_x());
        auto b = sheet();
        static_cast<void>(stroke(b, scattered, along_x()));
        require(a.surface().state_hash() == b.surface().state_hash());
        // Off the line by more than a radius: untouched without jitter,
        // reached with it.
        std::size_t reached = 0;
        for (std::uint32_t v = 0; v < s0.before.size(); ++v) {
            const float y = std::abs(s0.before[v].y);
            if (y < 0.12F || y > 0.19F || std::abs(s0.before[v].x) > 0.25F)
                continue;
            require(length(s0.moved(v)) == 0.F);
            reached += length(s1.moved(v)) > 0.F ? 1U : 0U;
        }
        require(reached > 0);

        std::vector<std::uint8_t> stripes(16 * 16);
        for (std::size_t i = 0; i < stripes.size(); ++i)
            stripes[i] = (i % 16) < 4 ? 255 : 0;
        auto turned = plain;
        turned.alpha = dcc::sculpt_alpha_from_luma(16, 16, stripes);
        auto steady = sheet();
        static_cast<void>(stroke(steady, turned, along_x()));
        turned.random_rotation = 1.F;
        auto c = sheet();
        static_cast<void>(stroke(c, turned, along_x()));
        auto d = sheet();
        static_cast<void>(stroke(d, turned, along_x()));
        require(c.surface().state_hash() == d.surface().state_hash());
        require(c.surface().state_hash() != steady.surface().state_hash());
    }

    std::cout << "surface deform tests passed\n";
}
