#include "dcc/paint_visibility.hpp"

#include <algorithm>
#include <cmath>

namespace dcc {

bool depth_valid(float depth) noexcept {
    // Both comparisons are false for NaN; +infinity fails the upper bound.
    return depth > 0.0F && depth < kPaintClearDepth;
}

float axis_gradient(float center, float negative, float positive, float base,
                    const VisibilityPolicy &policy) noexcept {
    const bool neg_valid = depth_valid(negative);
    const bool pos_valid = depth_valid(positive);
    const float dn = neg_valid ? negative - center : 0.0F;
    const float dp = pos_valid ? positive - center : 0.0F;
    if (neg_valid && pos_valid) {
        const float small = std::min(std::abs(dn), std::abs(dp));
        const float large = std::max(std::abs(dn), std::abs(dp));
        // A smooth plane straddles its center. The magnitude check stops an
        // occlusion jump on one side from masquerading as a steep slope.
        const bool straddles = dn * dp <= 0.0F;
        const bool balanced =
            large <= std::max(base, small) * policy.symmetry_ratio;
        if (straddles && balanced)
            return 0.5F * (dp - dn);
    }
    const float limit =
        std::max(base * policy.continuity_floor_scale,
                 std::abs(center) * policy.continuity_relative);
    float best = 0.0F;
    float best_abs = kPaintClearDepth;
    // Ties keep the negative side, matching the reference implementation.
    if (neg_valid && std::abs(dn) <= limit && std::abs(dn) < best_abs) {
        best = -dn;
        best_abs = std::abs(dn);
    }
    if (pos_valid && std::abs(dp) <= limit && std::abs(dp) < best_abs)
        best = dp;
    return best;
}

VisibilityDiagnostics
visibility_diagnostics(float candidate_depth, float center_depth,
                       const DepthNeighbors &neighbors, float subpixel_x,
                       float subpixel_y,
                       const VisibilityPolicy &policy) noexcept {
    if (!depth_valid(center_depth) || !depth_valid(candidate_depth))
        return {false, center_depth, 0.0F, 0.0F, 0.0F};
    const float base =
        std::max(policy.absolute_epsilon,
                 std::abs(center_depth) * policy.relative_epsilon);
    const auto [left, right, down, up] = neighbors;
    const float gx = axis_gradient(center_depth, left, right, base, policy);
    const float gy = axis_gradient(center_depth, down, up, base, policy);
    const float ox = std::clamp(subpixel_x, -0.5F, 0.5F);
    const float oy = std::clamp(subpixel_y, -0.5F, 0.5F);
    const float predicted = center_depth + gx * ox + gy * oy;
    // Prediction removes the first-order slope. The residual allowance is
    // bounded to a fraction of one pixel: enough for raster/sample mismatch,
    // not enough to bridge a full depth discontinuity.
    const float tolerance =
        base + policy.footprint_padding * (std::abs(gx) + std::abs(gy));
    return {candidate_depth <= predicted + tolerance, predicted, tolerance, gx,
            gy};
}

bool visible_surface(float candidate_depth, float center_depth,
                     const DepthNeighbors &neighbors, float subpixel_x,
                     float subpixel_y,
                     const VisibilityPolicy &policy) noexcept {
    return visibility_diagnostics(candidate_depth, center_depth, neighbors,
                                  subpixel_x, subpixel_y, policy)
        .visible;
}

// The literals below must match kDefaultVisibilityPolicy; a test asserts it.
std::string_view visibility_glsl_source() noexcept {
    return R"(const float FORMWRIGHT_CLEAR_DEPTH = 1e29;

bool formwright_depth_valid(float z)
{
    /* Both comparisons are false for NaN; +infinity fails the upper bound. */
    return z > 0.0 && z < FORMWRIGHT_CLEAR_DEPTH;
}

float formwright_axis_gradient(float center, float negative, float positive,
    float base)
{
    bool nv = formwright_depth_valid(negative);
    bool pv = formwright_depth_valid(positive);
    float dn = nv ? negative - center : 0.0;
    float dp = pv ? positive - center : 0.0;
    if (nv && pv) {
        float small = min(abs(dn), abs(dp));
        float large = max(abs(dn), abs(dp));
        bool straddles = dn * dp <= 0.0;
        bool balanced = large <= max(base, small) * 4.0;
        if (straddles && balanced) {
            return 0.5 * (dp - dn);
        }
    }
    float limit = max(base * 32.0, abs(center) * 2e-3);
    float best = 0.0;
    float best_abs = 1e30;
    if (nv && abs(dn) <= limit && abs(dn) < best_abs) {
        best = -dn;
        best_abs = abs(dn);
    }
    if (pv && abs(dp) <= limit && abs(dp) < best_abs) {
        best = dp;
    }
    return best;
}

bool formwright_visible_surface(sampler2D depth_tex, vec2 suv,
    float candidate_depth,
                           float absolute_epsilon, float relative_epsilon)
{
    ivec2 size = textureSize(depth_tex, 0);
    vec2 texel_pos = suv * vec2(size) - vec2(0.5);
    ivec2 p = clamp(ivec2(floor(suv * vec2(size))), ivec2(0), size - ivec2(1));
    vec2 offset = clamp(texel_pos - vec2(p), vec2(-0.5), vec2(0.5));
    float c = texelFetch(depth_tex, p, 0).r;
    if (!formwright_depth_valid(c) || !formwright_depth_valid(candidate_depth)) {
        return false;
    }
    ivec2 lo = ivec2(0);
    ivec2 hi = size - ivec2(1);
    float l = texelFetch(depth_tex, clamp(p + ivec2(-1, 0), lo, hi), 0).r;
    float r = texelFetch(depth_tex, clamp(p + ivec2( 1, 0), lo, hi), 0).r;
    float d = texelFetch(depth_tex, clamp(p + ivec2( 0,-1), lo, hi), 0).r;
    float u = texelFetch(depth_tex, clamp(p + ivec2( 0, 1), lo, hi), 0).r;
    float base = max(absolute_epsilon, abs(c) * relative_epsilon);
    float gx = formwright_axis_gradient(c, l, r, base);
    float gy = formwright_axis_gradient(c, d, u, base);
    float predicted = c + gx * offset.x + gy * offset.y;
    float tolerance = base + 0.25 * (abs(gx) + abs(gy));
    return candidate_depth <= predicted + tolerance;
}
)";
}

} // namespace dcc
