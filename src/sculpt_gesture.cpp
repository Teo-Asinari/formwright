#include "dcc/sculpt_gesture.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {

namespace {

// Pixels to UV: x across, y flipped so v runs up as the projection's does.
std::vector<GesturePoint> to_uv(std::span<const GesturePixel> pixels,
                                int width, int height) {
    std::vector<GesturePoint> out;
    out.reserve(pixels.size());
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);
    for (const auto p : pixels)
        out.push_back({p.x / w, 1.F - p.y / h});
    return out;
}

// Consecutive points closer than a pixel say nothing new; a closing point on
// top of the first says nothing either.
std::vector<GesturePixel> distinct(std::span<const GesturePixel> points) {
    std::vector<GesturePixel> out;
    for (const auto p : points) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y))
            continue;
        if (!out.empty() &&
            std::hypot(p.x - out.back().x, p.y - out.back().y) < 1.F)
            continue;
        out.push_back(p);
    }
    while (out.size() > 1 && std::hypot(out.back().x - out.front().x,
                                        out.back().y - out.front().y) < 1.F)
        out.pop_back();
    return out;
}

float area(std::span<const GesturePixel> polygon) {
    double twice = 0.0;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size();
         j = i++)
        twice += static_cast<double>(polygon[j].x) * polygon[i].y -
                 static_cast<double>(polygon[i].x) * polygon[j].y;
    return static_cast<float>(std::abs(twice) * 0.5);
}

} // namespace

std::vector<GesturePoint> gesture_polygon(GestureShape shape,
                                          std::span<const GesturePixel> points,
                                          int width, int height) {
    if (width <= 0 || height <= 0 || points.empty())
        return {};
    const auto first = points.front();
    const auto last = points.back();
    switch (shape) {
    case GestureShape::box: {
        const float x0 = std::min(first.x, last.x);
        const float x1 = std::max(first.x, last.x);
        const float y0 = std::min(first.y, last.y);
        const float y1 = std::max(first.y, last.y);
        if (!(x1 - x0 >= 2.F) || !(y1 - y0 >= 2.F))
            return {};
        const GesturePixel box[4]{{x0, y1}, {x1, y1}, {x1, y0}, {x0, y0}};
        return to_uv(box, width, height);
    }
    case GestureShape::line: {
        const float dx = last.x - first.x;
        const float dy = last.y - first.y;
        const float length = std::hypot(dx, dy);
        if (!(length >= 2.F))
            return {};
        // Far enough past every edge of the drawable that the quad stands in
        // for the whole half-plane.
        const float reach =
            4.F * static_cast<float>(std::max(width, height)) + length;
        const float ax = dx / length * reach;
        const float ay = dy / length * reach;
        // With y down, (dy, -dx) points to the left of the direction drawn.
        const float nx = dy / length * reach;
        const float ny = -dx / length * reach;
        const GesturePixel quad[4]{{first.x - ax, first.y - ay},
                                   {last.x + ax, last.y + ay},
                                   {last.x + ax + nx, last.y + ay + ny},
                                   {first.x - ax + nx, first.y - ay + ny}};
        return to_uv(quad, width, height);
    }
    case GestureShape::lasso:
    case GestureShape::polyline: {
        const auto polygon = distinct(points);
        if (polygon.size() < 3 || area(polygon) < 4.F)
            return {};
        return to_uv(polygon, width, height);
    }
    }
    return {};
}

} // namespace dcc
