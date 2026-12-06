#include "dcc/sculpt_tuning.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace dcc {
namespace {
// A slab: solid below z = 0, written as the signed-distance band brushes keep.
SparseVoxelVolume slab(float voxel, int half_x, int half_y) {
    SparseVoxelVolume volume(voxel);
    const int depth = half_y + static_cast<int>(kSculptBand);
    for (int z = -depth; z <= static_cast<int>(kSculptBand) + 1; ++z)
        for (int y = -half_y; y <= half_y; ++y)
            for (int x = -half_x; x <= half_x; ++x) {
                // Cell centres sit at (z + 0.5) voxels; distance inside is its
                // negation.
                const float density =
                    sculpt_density_of(-(static_cast<float>(z) + 0.5F));
                if (density > 0.0F)
                    volume.set_density({x, y, z}, density);
            }
    return volume;
}
// Height of the isosurface in the column over cell (x, y), in voxels, found by
// walking down from above and interpolating the 0.5 crossing.
float column_height(const SparseVoxelVolume &volume, int x, int y, int top) {
    float above = volume.density({x, y, top});
    for (int z = top - 1; z > -top; --z) {
        const float here = volume.density({x, y, z});
        if (here >= 0.5F) {
            const float t =
                above < here ? (0.5F - above) / (here - above) : 0.0F;
            // Crossing between the centres of z+1 (t=0) and z (t=1).
            return (static_cast<float>(z) + 1.5F) - t;
        }
        above = here;
    }
    return static_cast<float>(-top);
}
// Each pass follows the surface as it stood when the pass began, which is what
// SculptSession's pre-stroke raycast gives a real stroke: control points every
// quarter radius, at the column height under them.
void stroke(SparseVoxelVolume &volume, const SculptBrush &brush,
            float pressure, int passes, int top) {
    const float r = brush.radius, voxel = volume.voxel_size();
    for (int pass = 0; pass < passes; ++pass) {
        std::vector<SculptSample> line;
        // Dense, like pointer events on a slow stroke: spacing is the brush's
        // job.
        for (float x = -2.0F * r; x <= 2.0F * r + 1e-4F; x += 0.05F * r) {
            const auto cx = static_cast<int>(std::floor(x / voxel));
            line.push_back(
                {{x, 0.0F, column_height(volume, cx, 0, top) * voxel},
                 pressure});
        }
        (void)apply_sculpt_stroke(volume, line, brush);
    }
}
} // namespace

BrushReticle brush_reticle(const SculptBrush &brush, float pressure) {
    const float press = std::pow(
        std::clamp(std::isfinite(pressure) ? pressure : 1.0F, 0.0F, 1.0F),
        std::max(brush.pressure_gamma, 0.05F));
    BrushReticle out;
    out.radius = brush.pressure_size ? brush.radius * (0.2F + 0.8F * press)
                                     : brush.radius;
    // The dab's weight across its radius, as apply_sculpt_stroke shapes it;
    // crease cubes it to stay narrow.
    const int power = brush.mode == SculptBrushMode::crease ? 3 : 1;
    const auto weight = [&](float u) {
        const float x = std::clamp(1.0F - u, 0.0F, 1.0F);
        const float w = brush.falloff == SculptFalloff::constant
                            ? (u <= 1.0F ? 1.0F : 0.0F)
                        : brush.falloff == SculptFalloff::linear
                            ? x
                            : x * x * (3.0F - 2.0F * x);
        return std::pow(w, static_cast<float>(power));
    };
    // Where the weight crosses one half: bisection, since the falloffs are
    // monotone.
    float lo = 0.0F, hi = 1.0F;
    if (weight(1.0F) >= 0.5F)
        lo = 1.0F;
    for (int i = 0; i < 40 && lo < hi; ++i) {
        const float mid = 0.5F * (lo + hi);
        (weight(mid) >= 0.5F ? lo : hi) = mid;
    }
    out.falloff_radius = lo * out.radius;
    // One stroke raises its centre line by the per-stroke budget times the
    // weight's mean along a radius over the base falloff's (see
    // apply_sculpt_stroke).
    constexpr int kSteps = 256;
    float integral = 0.0F;
    for (int i = 0; i < kSteps; ++i)
        integral += weight((static_cast<float>(i) + 0.5F) / kSteps) / kSteps;
    const float mean = brush.falloff == SculptFalloff::constant ? 1.0F : 0.5F;
    float sign = 0.0F;
    switch (brush.mode) {
    case SculptBrushMode::add:
    case SculptBrushMode::inflate:
    case SculptBrushMode::clay_add:
    case SculptBrushMode::clay_strips:
        sign = 1.0F;
        break;
    case SculptBrushMode::subtract:
    case SculptBrushMode::crease:
        sign = -1.0F;
        break;
    case SculptBrushMode::smooth:
    case SculptBrushMode::flatten:
        sign = 0.0F;
        break;
    case SculptBrushMode::fill:
    case SculptBrushMode::height_stamp:
        sign = 1.0F;
        break;
    case SculptBrushMode::scrape:
        sign = -1.0F;
        break;
    // Pinch moves the surface across itself, not along its normal, so there is
    // no displacement for the reticle's stem to show.
    case SculptBrushMode::pinch:
        sign = 0.0F;
        break;
    }
    // Inverted, a brush moves the surface the same distance the other way.
    if (brush.invert)
        sign = -sign;
    if (brush.mode == SculptBrushMode::height_stamp) {
        // One stamp, white at full depth: strength times the radius.
        out.stroke_displacement = sign * brush.strength * press * out.radius;
        return out;
    }
    out.stroke_displacement = sign * kSculptStrokeGain * brush.strength *
                              press * out.radius * integral / mean;
    return out;
}

// Brushes with nothing to do on a flat slab: smooth and flatten relax toward a
// surface that is already flat, and scrape, fill and pinch all work against a
// plane fitted to the surface itself. Each is measured on a ridge raised
// first.
bool needs_ridge(SculptBrushMode mode) {
    return mode == SculptBrushMode::smooth ||
           mode == SculptBrushMode::flatten ||
           mode == SculptBrushMode::scrape || mode == SculptBrushMode::fill ||
           mode == SculptBrushMode::pinch;
}

StrokeResponse measure_stroke(SculptBrush brush, int radius_voxels,
                              float pressure, int passes) {
    const float voxel = 1.0F / static_cast<float>(radius_voxels);
    brush.radius = 1.0F; // everything below is in radii
    const int half_x = radius_voxels * 3 + 4, half_y = radius_voxels * 2 + 4;
    auto volume = slab(voxel, half_x, half_y);
    const int top = radius_voxels * 3 + 8;
    const auto profile = [&] {
        std::vector<float> h;
        for (int y = -half_y + 2; y <= half_y - 2; ++y)
            h.push_back(column_height(volume, 0, y, top));
        return h;
    };
    const auto before = profile();
    if (needs_ridge(brush.mode)) {
        SculptBrush ridge = brush;
        ridge.mode = SculptBrushMode::add;
        // The ridge is what smooth and flatten are measured against, so it is
        // raised by a plain add even when the brush under test is inverted.
        // Inheriting the inversion dug a trench instead, and then reported
        // sharpening it as a loss.
        ridge.invert = false;
        stroke(volume, ridge, 1.0F, 3, top);
    }
    const auto base = profile();
    stroke(volume, brush, pressure, passes, top);
    const auto after = profile();
    const bool relative = needs_ridge(brush.mode);
    // Displacement across the stroke, in voxels. The brushes that work against
    // a shape report the change of the ridge they were given; the rest the
    // change of the flat slab.
    std::vector<float> delta(after.size());
    for (std::size_t i = 0; i < after.size(); ++i)
        delta[i] = after[i] - (relative ? base[i] : before[i]);
    float peak = 0.0F;
    for (const float d : delta)
        if (std::abs(d) > std::abs(peak))
            peak = d;
    std::size_t wide = 0;
    for (const float d : delta)
        if (peak != 0.0F && d / peak >= 0.5F)
            ++wide;
    // The stroke runs along x at y = 0, so the middle of the profile is its
    // centre line.
    const float centre = delta.empty() ? 0.0F : delta[delta.size() / 2];
    return {peak * voxel, static_cast<float>(wide) * voxel, centre * voxel};
}

} // namespace dcc
