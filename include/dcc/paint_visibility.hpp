#pragma once

#include <array>
#include <string_view>

namespace dcc {

// Front-surface visibility policy for projected GPU painting.
//
// The depth prepass and the UV-space paint pass sample the same surface at
// different screen positions. Comparing their linear depths against a small
// constant epsilon opens cracks on sloped surfaces; simply widening that
// epsilon lets a nearby rear shell through. This predicts the front depth from
// an exact local texel neighborhood and only trusts gradients that look
// continuous.
//
// `visible_surface` is the CPU reference. `kVisibilityGlslSource` is the
// matching shader helper, so the GPU path and the tested reference share one
// definition of "front surface". Depth values are positive linear view-space
// depth; the prepass clears to a large sentinel.

inline constexpr float kPaintClearDepth = 1.0e29F;

struct VisibilityPolicy {
    float absolute_epsilon{1.0e-4F};
    float relative_epsilon{1.0e-5F};
    // Hard ceiling for trusting a one-sided gradient. Symmetric, sign-opposed
    // samples may exceed it: they are strong evidence for a steep continuous
    // plane.
    float continuity_relative{2.0e-3F};
    float continuity_floor_scale{32.0F};
    float symmetry_ratio{4.0F};
    float footprint_padding{0.25F};
};

inline constexpr VisibilityPolicy kDefaultVisibilityPolicy{};

// Neighbors are ordered (left, right, down, up).
using DepthNeighbors = std::array<float, 4>;

struct VisibilityDiagnostics {
    bool visible{};
    float predicted{};
    float tolerance{};
    float gradient_x{};
    float gradient_y{};
};

[[nodiscard]] bool depth_valid(float depth) noexcept;

// Conservative depth-per-pixel gradient for one screen axis.
[[nodiscard]] float axis_gradient(
    float center, float negative, float positive, float base,
    const VisibilityPolicy &policy = kDefaultVisibilityPolicy) noexcept;

// `subpixel` is the candidate position relative to the center of the fetched
// depth texel, conventionally in [-0.5, 0.5] on each axis.
[[nodiscard]] VisibilityDiagnostics visibility_diagnostics(
    float candidate_depth, float center_depth, const DepthNeighbors &neighbors,
    float subpixel_x = 0.0F, float subpixel_y = 0.0F,
    const VisibilityPolicy &policy = kDefaultVisibilityPolicy) noexcept;

// Whether a projected fragment belongs to the front visible surface.
[[nodiscard]] bool visible_surface(
    float candidate_depth, float center_depth, const DepthNeighbors &neighbors,
    float subpixel_x = 0.0F, float subpixel_y = 0.0F,
    const VisibilityPolicy &policy = kDefaultVisibilityPolicy) noexcept;

// GLSL implementation of the same policy, for prepending to a fragment source.
// Exposes `formwright_visible_surface(sampler2D, vec2 suv, float
// candidate_depth, float absolute_epsilon, float relative_epsilon)`.
[[nodiscard]] std::string_view visibility_glsl_source() noexcept;

} // namespace dcc
