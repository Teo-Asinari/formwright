#pragma once
// Screen gestures for sculpting: a box, a lasso, a line or a polyline drawn
// over the viewport, turned into the screen region a sculpt operation acts
// on. Every shape comes out as one polygon, so an operation -- mask, hide,
// face set, trim -- is written once against a polygon and works with all
// four.
#include "dcc/surface_sculpt.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace dcc {

enum class GestureShape : std::uint8_t { box, lasso, line, polyline };
inline constexpr std::size_t kGestureShapeCount = 4;
inline constexpr const char *kGestureShapeNames[kGestureShapeCount]{
    "Box", "Lasso", "Line", "Polyline"};

// A point in drawable pixels, y down, as the pointer reports it.
struct GesturePixel {
    float x{};
    float y{};
};

using GesturePoint = SurfaceSculptSession::MaskGesturePoint;

// The region a gesture selects, in SculptScreenProjection's UV (0 to 1 across
// the drawable, v up), or empty when the gesture is too small to mean
// anything.
//   box       the rectangle the first and last points span
//   lasso     the closed path through every point
//   polyline  the same, from its placed corners
//   line      everything on the left of the line from the first point to
//             the last, as seen on screen; drawing it the other way selects
//             the other side
// Points within a pixel of the previous one are dropped. A box or line needs
// two pixels of extent, a polygon three distinct corners and four square
// pixels of area.
[[nodiscard]] std::vector<GesturePoint>
gesture_polygon(GestureShape shape, std::span<const GesturePixel> points,
                int width, int height);

} // namespace dcc
