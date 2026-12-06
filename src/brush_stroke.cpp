#include "dcc/brush_stroke.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dcc {
namespace {

float smoothstep(float edge0, float edge1, float x) noexcept {
    const float t =
        std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-8F), 0.F, 1.F);
    return t * t * (3.F - 2.F * t);
}

} // namespace

float dab_spacing(float radius_px, float factor, float minimum) noexcept {
    if (!(radius_px > 0.F))
        return std::max(minimum, 1e-3F);
    return std::max(minimum, radius_px * factor);
}

float brush_falloff(float distance_px, float radius_px,
                    float hardness) noexcept {
    const float radius = std::max(radius_px, 1e-6F);
    const float t = distance_px / radius;
    // 0.999 rather than 1.0: a fully hard brush still needs a non-empty
    // smoothstep interval, otherwise the rim texel is undefined.
    const float h = std::clamp(hardness, 0.F, 0.999F);
    return std::clamp(1.F - smoothstep(h, 1.F, t), 0.F, 1.F);
}

DabBounds dab_batch_bounds(std::span<const BrushDab> dabs,
                           float radius_px) noexcept {
    if (dabs.empty())
        return {std::numeric_limits<float>::infinity(),
                std::numeric_limits<float>::infinity(),
                -std::numeric_limits<float>::infinity(),
                -std::numeric_limits<float>::infinity()};
    const float radius = std::max(radius_px, 0.F);
    DabBounds bounds{dabs.front().x, dabs.front().y, dabs.front().x,
                     dabs.front().y};
    for (const auto &dab : dabs) {
        bounds.min_x = std::min(bounds.min_x, dab.x);
        bounds.min_y = std::min(bounds.min_y, dab.y);
        bounds.max_x = std::max(bounds.max_x, dab.x);
        bounds.max_y = std::max(bounds.max_y, dab.y);
    }
    bounds.min_x -= radius;
    bounds.min_y -= radius;
    bounds.max_x += radius;
    bounds.max_y += radius;
    return bounds;
}

float batch_coverage(std::span<const BrushDab> dabs, float x_px, float y_px,
                     float radius_px, float hardness, float opacity) noexcept {
    // Transmittance, not coverage, is what composes multiplicatively.
    float transmit = 1.F;
    for (const auto &dab : dabs) {
        const float dx = x_px - dab.x;
        const float dy = y_px - dab.y;
        const float distance = std::sqrt(dx * dx + dy * dy);
        if (!(distance < std::max(radius_px, 1e-6F)))
            continue;
        transmit *=
            1.F - brush_falloff(distance, radius_px, hardness) * opacity;
    }
    return std::clamp(1.F - transmit, 0.F, 1.F);
}

DabRun interpolate_dabs(float x0, float y0, float x1, float y1, float spacing,
                        float leftover, std::size_t max_dabs, float pressure0,
                        float pressure1) {
    DabRun run;
    const float step = spacing > 1e-4F ? spacing : 1e-4F;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float length = std::sqrt(dx * dx + dy * dy);
    const float carried = std::max(leftover, 0.F);
    if (!(length > 0.F)) {
        run.leftover = carried;
        return run;
    }
    // Distance measured from the start of the *previous* dab, so the first dab
    // of this segment lands wherever the carried distance runs out.
    const float total = carried + length;
    auto count = static_cast<std::size_t>(std::floor(total / step));
    if (count > max_dabs) {
        count = max_dabs;
        run.truncated = true;
    }
    run.dabs.reserve(count);
    for (std::size_t i = 1; i <= count; ++i) {
        const float travelled = static_cast<float>(i) * step - carried;
        const float t = std::clamp(travelled / length, 0.F, 1.F);
        run.dabs.push_back(
            {x0 + dx * t, y0 + dy * t, t,
             std::clamp(std::lerp(pressure0, pressure1, t), 0.F, 1.F)});
    }
    // A truncated segment restarts spacing from its end: carrying the dropped
    // distance would only queue the same flood again on the next event.
    run.leftover =
        run.truncated ? 0.F : total - static_cast<float>(count) * step;
    return run;
}

std::vector<std::array<float, 3>> mirror_images(bool x, bool y, bool z) {
    const std::array<bool, 3> armed{x, y, z};
    std::vector<std::array<float, 3>> images{{1.F, 1.F, 1.F}};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (!armed[axis])
            continue;
        const auto count = images.size();
        for (std::size_t i = 0; i < count; ++i) {
            auto flipped = images[i];
            flipped[axis] = -1.F;
            images.push_back(flipped);
        }
    }
    return images;
}

} // namespace dcc
