// Screen gestures: each shape selects the region it is drawn around, a line
// selects the side on its left, and a gesture too small to mean anything
// selects nothing rather than a sliver.
#include "dcc/sculpt_gesture.hpp"

#include <cmath>
#include <functional>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition,
             std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("sculpt gesture test failed at line " +
                                 std::to_string(where.line()));
}

// A 2 x 2 sheet seen straight on, filling a 200 x 200 drawable: pixel (x, y)
// is world (x / 100 - 1, 1 - y / 100).
constexpr int kSize = 200;

dcc::SurfaceSculptSession sheet() {
    return dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_sheet(1.F, 1.F, 0.05F));
}

// Masks with the gesture, then checks every vertex away from the edge
// against `inside`, which takes world x and y.
void check(dcc::GestureShape shape, std::vector<dcc::GesturePixel> points,
           const std::function<bool(float, float)> &inside) {
    auto session = sheet();
    const auto polygon = dcc::gesture_polygon(shape, points, kSize, kSize);
    require(!polygon.empty());
    const auto projection = dcc::sculpt_ortho_xy(-1.F, 1.F, -1.F, 1.F);
    require(session.apply_mask_gesture(projection, polygon));
    const auto &mesh = session.surface();
    std::size_t in = 0, out = 0;
    for (std::uint32_t v = 0; v < mesh.vertex_capacity(); ++v) {
        if (!mesh.vertex_alive(v))
            continue;
        const auto p = mesh.position(v);
        // A vertex within half an edge of the boundary could fall either
        // way.
        bool near_edge = false;
        for (const float dx : {-0.03F, 0.03F})
            for (const float dy : {-0.03F, 0.03F})
                near_edge |= inside(p.x + dx, p.y + dy) != inside(p.x, p.y);
        if (near_edge)
            continue;
        const bool masked = mesh.mask(v) == 1.F;
        require(masked == inside(p.x, p.y));
        ++(masked ? in : out);
    }
    require(in > 0 && out > 0);
}

} // namespace

int main() {
    using dcc::GestureShape;

    // Box: dragged from either corner, the same rectangle.
    check(GestureShape::box, {{150.F, 150.F}, {50.F, 50.F}},
          [](float x, float y) {
              return x > -0.5F && x < 0.5F && y > -0.5F && y < 0.5F;
          });

    // Line: left of the direction drawn. Left to right across the middle
    // selects the top of the screen; right to left, the bottom.
    check(GestureShape::line, {{20.F, 100.F}, {180.F, 100.F}},
          [](float, float y) { return y > 0.F; });
    check(GestureShape::line, {{180.F, 100.F}, {20.F, 100.F}},
          [](float, float y) { return y < 0.F; });
    // A short diagonal still divides the whole screen: the quad reaches past
    // every edge.
    check(GestureShape::line, {{95.F, 105.F}, {105.F, 95.F}},
          [](float x, float y) { return y > x; });

    // Lasso: a triangle, point by point, with repeats that add nothing.
    check(GestureShape::lasso,
          {{100.F, 20.F},
           {100.F, 20.2F},
           {180.F, 180.F},
           {20.F, 180.F},
           {100.F, 20.F}},
          [](float x, float y) {
              // Inside the triangle (0, 0.8), (0.8, -0.8), (-0.8, -0.8).
              return y > -0.8F && y < 0.8F - 2.F * std::abs(x);
          });

    // Polyline: a concave L, which a box or convex hull would get wrong.
    check(GestureShape::polyline,
          {{20.F, 20.F},
           {100.F, 20.F},
           {100.F, 100.F},
           {180.F, 100.F},
           {180.F, 180.F},
           {20.F, 180.F}},
          [](float x, float y) {
              return x > -0.8F && y > -0.8F && (x < 0.F || y < 0.F) &&
                     x < 0.8F && y < 0.8F;
          });

    // Too small, degenerate, or not a number: no region at all.
    const auto empty = [](GestureShape shape,
                          std::vector<dcc::GesturePixel> points) {
        return dcc::gesture_polygon(shape, points, kSize, kSize).empty();
    };
    require(empty(GestureShape::box, {{10.F, 10.F}, {11.F, 40.F}}));
    require(empty(GestureShape::line, {{10.F, 10.F}, {10.5F, 10.5F}}));
    require(empty(GestureShape::lasso, {{10.F, 10.F}, {50.F, 50.F}}));
    require(empty(GestureShape::polyline,
                  {{10.F, 10.F}, {50.F, 50.F}, {90.F, 90.F}}));
    require(empty(GestureShape::lasso,
                  {{10.F, 10.F}, {NAN, 10.F}, {10.F, 10.5F}, {10.5F, 10.F}}));
    require(empty(GestureShape::box, {}));
    require(dcc::gesture_polygon(
                GestureShape::box,
                std::vector<dcc::GesturePixel>{{0.F, 0.F}, {9.F, 9.F}}, 0,
                kSize)
                .empty());

    std::cout << "sculpt gesture tests passed\n";
}
