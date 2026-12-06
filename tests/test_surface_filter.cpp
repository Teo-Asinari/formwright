// Mesh filters, measured on a unit icosphere: each moves the surface the
// way its name says, the mask holds vertices still, cancelling and undo
// restore the exact state, and the result does not depend on the thread
// count.
#include "dcc/surface_sculpt.hpp"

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
        throw std::runtime_error("surface filter test failed at line " +
                                 std::to_string(where.line()));
}

struct Radii {
    double mean{}, spread{};
};

// Distance of every live vertex from the origin: its mean, and its standard
// deviation, which is how rough the sphere is.
Radii radii(const dcc::SurfaceMesh &mesh) {
    double sum = 0, squares = 0;
    std::size_t count = 0;
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
        if (!mesh.vertex_alive(v))
            continue;
        const auto p = mesh.position(v);
        const double r = std::sqrt(static_cast<double>(p.x) * p.x +
                                   static_cast<double>(p.y) * p.y +
                                   static_cast<double>(p.z) * p.z);
        sum += r;
        squares += r * r;
        ++count;
    }
    const double mean = sum / static_cast<double>(count);
    return {mean,
            std::sqrt(std::max(
                squares / static_cast<double>(count) - mean * mean, 0.0))};
}

dcc::SurfaceSculptSession sphere() {
    return dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.F, 4));
}

// A sphere made rough by the random filter at full strength.
dcc::SurfaceSculptSession rough_sphere() {
    auto s = sphere();
    require(s.apply_filter(dcc::MeshFilter::random, 1.F));
    return s;
}

} // namespace

int main() {
    using dcc::MeshFilter;
    // The icosphere's half-diagonal is sqrt(3): inflate and sharpen reach a
    // tenth of it at an amount of 1.
    const double reach = 0.1 * std::sqrt(3.0);

    // Random roughens, deterministically.
    {
        const auto a = rough_sphere();
        const auto b = rough_sphere();
        require(a.surface().state_hash() == b.surface().state_hash());
        require(radii(a.surface()).spread >
                radii(sphere().surface()).spread + 0.005);
    }

    // Smooth takes most of that roughness out; negative smooth adds to it.
    {
        auto s = rough_sphere();
        const auto before = radii(s.surface());
        require(s.apply_filter(MeshFilter::smooth, 0.5F));
        require(radii(s.surface()).spread < before.spread * 0.5);
        auto t = rough_sphere();
        require(t.apply_filter(MeshFilter::smooth, -0.5F));
        require(radii(t.surface()).spread > before.spread);
    }

    // Sharpen exaggerates the same roughness, and negative sharpen evens it.
    {
        auto s = rough_sphere();
        const auto before = radii(s.surface()).spread;
        require(s.apply_filter(MeshFilter::sharpen, 0.5F));
        require(radii(s.surface()).spread > before * 1.2);
        auto t = rough_sphere();
        require(t.apply_filter(MeshFilter::sharpen, -0.5F));
        require(radii(t.surface()).spread < before);
    }

    // Inflate moves every vertex out along its normal by amount * reach.
    {
        auto s = sphere();
        const auto before = radii(s.surface()).mean;
        require(s.apply_filter(MeshFilter::inflate, 0.5F));
        require(std::abs(radii(s.surface()).mean - before - 0.5 * reach) <
                1e-3);
    }

    // Scale grows about the centre by the amount.
    {
        auto s = sphere();
        const auto before = radii(s.surface()).mean;
        require(s.apply_filter(MeshFilter::scale, 0.5F));
        require(std::abs(radii(s.surface()).mean - before * 1.5) < 1e-3);
    }

    // Sphere rounds a squashed sphere: full strength leaves no spread.
    {
        auto squashed = dcc::make_surface_icosphere(1.F, 4);
        for (auto &vertex : squashed.vertices)
            vertex.position.z *= 0.4F;
        auto s = dcc::SurfaceSculptSession::from_mesh(squashed);
        const auto before = radii(s.surface()).spread;
        require(s.apply_filter(MeshFilter::sphere, 1.F));
        require(radii(s.surface()).spread < before * 0.05);
    }

    // Relax moves vertices across the surface, not off it.
    {
        auto s = sphere();
        const auto hash = s.surface().state_hash();
        require(s.apply_filter(MeshFilter::relax, 1.F));
        require(s.surface().state_hash() != hash);
        require(std::abs(radii(s.surface()).mean - 1.0) < 0.01);
    }

    // The mask holds: masking the +x half keeps it exactly where it was.
    {
        auto s = sphere();
        const auto projection = dcc::sculpt_ortho_xy(-1.1F, 1.1F, -1.1F, 1.1F);
        using Point = dcc::SurfaceSculptSession::MaskGesturePoint;
        const std::vector<Point> right{
            {0.5F, 0.F}, {1.F, 0.F}, {1.F, 1.F}, {0.5F, 1.F}};
        require(s.apply_mask_gesture(projection, right));
        std::vector<dcc::Vec3> before(s.surface().vertex_capacity());
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v)
            before[v] = s.surface().position(v);
        require(s.apply_filter(MeshFilter::inflate, 1.F));
        std::size_t moved = 0;
        for (std::uint32_t v = 0; v < s.surface().vertex_capacity(); ++v) {
            if (!s.surface().vertex_alive(v))
                continue;
            const bool still = s.surface().position(v) == before[v];
            if (s.surface().mask(v) == 1.F)
                require(still);
            moved += still ? 0U : 1U;
        }
        require(moved > 0);
    }

    // A live drag: updates are evaluated from the start, so going back to
    // zero is where it began; cancelling restores the exact state; keeping
    // is one undo record.
    {
        auto s = sphere();
        const auto clean = s.surface().state_hash();
        require(s.begin_filter(MeshFilter::inflate));
        require(!s.undo());
        require(s.update_filter(0.8F));
        require(s.update_filter(-0.3F));
        require(s.finish_filter(false));
        require(s.surface().state_hash() == clean && !s.can_undo());
        require(s.begin_filter(MeshFilter::scale));
        require(s.update_filter(0.2F));
        require(s.finish_filter(true));
        const auto kept = s.surface().state_hash();
        require(kept != clean);
        require(s.undo() && s.surface().state_hash() == clean);
        require(s.redo() && s.surface().state_hash() == kept);
    }

    // The same result on one thread as on many.
    {
        auto many = rough_sphere();
        require(many.apply_filter(MeshFilter::smooth, 0.7F));
        const auto threads = dcc::sculpt_threads();
        dcc::set_sculpt_threads(1);
        auto one = rough_sphere();
        require(one.apply_filter(MeshFilter::smooth, 0.7F));
        dcc::set_sculpt_threads(threads);
        require(one.surface().state_hash() == many.surface().state_hash());
    }

    // Nothing to do: a fully masked mesh refuses, and so does a non-number.
    {
        auto s = sphere();
        require(s.invert_mask());
        require(!s.begin_filter(MeshFilter::smooth));
        require(s.clear_mask());
        require(s.begin_filter(MeshFilter::smooth));
        require(!s.update_filter(NAN));
        require(!s.finish_filter(true));
    }

    std::cout << "surface filter tests passed\n";
}
