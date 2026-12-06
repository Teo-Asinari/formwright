// The hand's triangles (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4): a hand
// stroke marks what it changed, in its own undo record; a protected stroke
// leaves every marked triangle exactly as it was, dynamic topology included,
// while it changes the rest; the marks travel through split halves, regions,
// the journal and a remesh.
#include "dcc/surface_sculpt.hpp"
#include "scratch_path.hpp"

#include <array>
#include <bit>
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
        throw std::runtime_error("surface hand test failed at line " +
                                 std::to_string(where.line()));
}

dcc::SurfaceSculptSession sphere(const std::filesystem::path &journal = {}) {
    return dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.F, 4), journal);
}

void stroke(dcc::SurfaceSculptSession &s, const dcc::SurfaceBrush &brush,
            std::vector<dcc::Vec3> points, bool hand, bool protect) {
    s.set_stroke_author(hand, protect);
    s.begin();
    for (const auto p : points)
        static_cast<void>(s.dab(p, brush, 1.F));
    s.finish();
}

dcc::SurfaceBrush draw(float radius) {
    dcc::SurfaceBrush b;
    b.mode = dcc::SurfaceBrushMode::draw;
    b.radius = radius;
    b.strength = 0.8F;
    return b;
}

// Across the front of the sphere, top to bottom.
std::vector<dcc::Vec3> across_front() {
    std::vector<dcc::Vec3> points;
    for (int i = -6; i <= 6; ++i) {
        const float y = static_cast<float>(i) * 0.1F;
        points.push_back({0.F, y, std::sqrt(1.F - y * y)});
    }
    return points;
}

bool same(dcc::Vec3 a, dcc::Vec3 b) {
    return std::bit_cast<std::uint32_t>(a.x) ==
               std::bit_cast<std::uint32_t>(b.x) &&
           std::bit_cast<std::uint32_t>(a.y) ==
               std::bit_cast<std::uint32_t>(b.y) &&
           std::bit_cast<std::uint32_t>(a.z) ==
               std::bit_cast<std::uint32_t>(b.z);
}

struct HandSnapshot {
    std::vector<std::uint32_t> triangles;
    std::vector<std::array<std::uint32_t, 3>> corners;
    std::vector<dcc::Vec3> positions; // three per triangle
};

HandSnapshot hand_of(const dcc::SurfaceMesh &m) {
    HandSnapshot out;
    for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t) {
        if (!m.triangle_alive(t) || !m.triangle_hand(t))
            continue;
        out.triangles.push_back(t);
        const auto c = m.triangle(t);
        out.corners.push_back(c);
        for (const auto v : c)
            out.positions.push_back(m.position(v));
    }
    return out;
}

} // namespace

int main() {
    // A hand stroke marks what it changed, near where it went, as one undo
    // record; a stroke not the hand's marks nothing.
    {
        auto s = sphere();
        stroke(s, draw(0.25F), {{0.F, 0.F, 1.F}}, false, false);
        require(s.surface().hand_count() == 0);
        const auto undos = s.can_undo();
        stroke(s, draw(0.25F), {{1.F, 0.F, 0.F}}, true, false);
        const auto &m = s.surface();
        require(undos && m.hand_count() > 0);
        for (const auto t : hand_of(m).triangles) {
            const auto c = m.triangle(t);
            require(m.position(c[0]).x > 0.4F);
        }
        const auto marked = m.hand_count();
        require(s.undo());
        // The stroke's undo takes its marks with it.
        require(s.surface().hand_count() == 0);
        require(s.redo() && s.surface().hand_count() == marked);
        require(!s.surface().guard_hand());
    }

    // Protected, an agent stroke across the hand's work leaves every marked
    // triangle as it was -- corners and positions to the bit, dynamic
    // topology on -- and changes the surface around it. Unprotected, the
    // same stroke changes the hand's work too.
    for (const bool protect : {true, false}) {
        auto s = sphere();
        require(s.detail().mode != dcc::DetailMode::off);
        stroke(s, draw(0.2F), {{0.F, 0.F, 1.F}}, true, false);
        const auto before = hand_of(s.surface());
        require(!before.triangles.empty());
        const auto hash = s.surface().state_hash();
        stroke(s, draw(0.45F), across_front(), false, protect);
        const auto &m = s.surface();
        require(m.state_hash() != hash);
        require(!m.guard_hand());
        bool kept = m.hand_count() == before.triangles.size();
        for (std::size_t i = 0; kept && i < before.triangles.size(); ++i) {
            const auto t = before.triangles[i];
            kept = m.triangle_alive(t) && m.triangle_hand(t) &&
                   m.triangle(t) == before.corners[i];
            for (std::uint32_t k = 0; kept && k < 3; ++k)
                kept = same(m.position(before.corners[i][k]),
                            before.positions[3 * i + k]);
        }
        require(kept == protect);
        // The agent's stroke is not the hand's.
        if (protect)
            require(m.hand_count() == before.triangles.size());
    }

    // Split halves stay the hand's.
    {
        auto m =
            dcc::SurfaceMesh::from_mesh(dcc::make_surface_icosphere(1.F, 2));
        m.begin_edit();
        m.set_hand(std::vector<std::uint32_t>{0}, true);
        require(m.hand_count() == 1);
        require(m.can_split(0));
        static_cast<void>(m.split_edge(0));
        static_cast<void>(m.end_edit());
        require(m.hand_count() == 2);
        // Guarded, an edge of the hand's cannot split, collapse or flip.
        m.set_guard_hand(true);
        require(!m.can_split(0));
        m.set_guard_hand(false);
    }

    // Regions carry the marks out of a session and back in; clearing them is
    // one undo record.
    {
        auto s = sphere();
        stroke(s, draw(0.25F), {{0.F, 1.F, 0.F}}, true, false);
        const auto regions = s.regions();
        require(!regions.hand.empty());
        const auto mesh = s.surface().to_mesh(dcc::MeshId{1}, "hand");
        auto again = dcc::SurfaceSculptSession::from_mesh(mesh, {}, &regions);
        require(again.surface().hand_count() == s.surface().hand_count());
        require(again.regions() == regions);
        require(sphere().regions().hand.empty());
        const auto marked = s.surface().hand_count();
        require(s.clear_hand() && s.surface().hand_count() == 0);
        require(s.undo() && s.surface().hand_count() == marked);
    }

    // The journal replays the marks.
    {
        const auto path =
            dcc::test::scratch_path("formwright_surface_hand_test");
        std::uint64_t expected{};
        std::size_t marked{};
        {
            auto s = sphere(path);
            stroke(s, draw(0.25F), {{0.F, 0.F, -1.F}}, true, false);
            stroke(s, draw(0.4F), {{0.F, 0.2F, -0.98F}}, false, true);
            expected = s.surface().state_hash();
            marked = s.surface().hand_count();
        }
        const auto recovered = dcc::SurfaceSculptSession::recover(
            dcc::make_surface_icosphere(1.F, 4), path);
        require(marked > 0);
        require(recovered.surface().hand_count() == marked);
        require(recovered.surface().state_hash() == expected);
        dcc::test::remove_scratch(path);
    }

    // A remesh carries the marks to the new surface, where they were.
    {
        auto s = sphere();
        stroke(s, draw(0.25F), {{-1.F, 0.F, 0.F}}, true, false);
        const dcc::SurfaceMesh old = s.surface();
        require(s.replace_mesh(
            dcc::SurfaceMesh::from_mesh(dcc::make_surface_icosphere(1.F, 5)),
            &old, 0.2F));
        const auto &m = s.surface();
        require(m.hand_count() > 0);
        for (std::uint32_t t = 0; t < m.triangle_capacity(); ++t)
            if (m.triangle_alive(t) && m.triangle_hand(t))
                require(m.position(m.triangle(t)[0]).x < -0.4F);
    }

    std::cout << "surface hand tests passed\n";
}
