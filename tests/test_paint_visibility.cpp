#include "dcc/paint_visibility.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace dcc;

namespace {

constexpr VisibilityPolicy kPolicy{};
// A flat surface one unit from the eye; neighbors at the same depth.
constexpr DepthNeighbors kFlat{1.0F, 1.0F, 1.0F, 1.0F};

bool nearly(float a, float b, float tolerance = 1e-6F) {
    return std::abs(a - b) <= tolerance;
}

void invalid_depths_are_never_visible() {
    constexpr float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    assert(!visible_surface(1.0F, 0.0F, kFlat)); // center at zero
    assert(!visible_surface(0.0F, 1.0F, kFlat)); // candidate at zero
    assert(
        !visible_surface(1.0F, kPaintClearDepth, kFlat)); // cleared sentinel
    assert(!visible_surface(kPaintClearDepth, 1.0F, kFlat));
    assert(!visible_surface(inf, 1.0F, kFlat));
    assert(!visible_surface(1.0F, inf, kFlat));
    assert(!visible_surface(nan, 1.0F, kFlat));
    assert(!visible_surface(1.0F, nan, kFlat));
    assert(!depth_valid(-1.0F));
}

void flat_surface_accepts_itself_and_rejects_a_rear_shell() {
    assert(visible_surface(1.0F, 1.0F, kFlat));
    // Within the absolute epsilon: raster/sample mismatch, still the front
    // surface.
    assert(visible_surface(1.0F + 0.5e-4F, 1.0F, kFlat));
    // A shell a centimetre behind is a different surface and must be rejected.
    assert(!visible_surface(1.01F, 1.0F, kFlat));
    // Nearer than the front surface is always accepted.
    assert(visible_surface(0.5F, 1.0F, kFlat));
}

void sloped_surface_predicts_depth_instead_of_widening_epsilon() {
    // A plane sloping 0.02 depth per pixel along x. Sampling half a texel to
    // the right of the fetched centre must not read as an occluded fragment:
    // this is the crack a constant epsilon produces.
    constexpr DepthNeighbors slope{0.98F, 1.02F, 1.0F, 1.0F};
    const auto diagnostics =
        visibility_diagnostics(1.01F, 1.0F, slope, 0.5F, 0.0F);
    assert(nearly(diagnostics.gradient_x, 0.02F));
    assert(nearly(diagnostics.gradient_y, 0.0F));
    assert(nearly(diagnostics.predicted, 1.01F));
    assert(diagnostics.visible);
    // The same candidate at the texel centre is genuinely behind the surface.
    assert(!visible_surface(1.01F, 1.0F, slope, 0.0F, 0.0F));
    // The slope is symmetric, so the opposite subpixel offset predicts nearer.
    assert(visible_surface(0.99F, 1.0F, slope, -0.5F, 0.0F));
}

void one_sided_occlusion_jump_is_not_trusted_as_a_slope() {
    // The right neighbour belongs to a far background, not to this surface. A
    // naive central difference would invent a huge gradient and admit the
    // shell behind. base = 1e-4, so the continuity limit is 32 * 1e-4
    // = 3.2e-3.
    constexpr DepthNeighbors jump{1.0F, 5.0F, 1.0F, 1.0F};
    const auto diagnostics =
        visibility_diagnostics(1.5F, 1.0F, jump, 0.5F, 0.0F);
    assert(nearly(diagnostics.gradient_x, 0.0F));
    assert(!diagnostics.visible);
    // A sign-opposed pair that is badly unbalanced does not earn the central
    // difference, but the near side is still continuous, so it supplies the
    // gradient on its own rather than the far side's occlusion jump.
    constexpr DepthNeighbors unbalanced{0.999F, 5.0F, 1.0F, 1.0F};
    const auto near_side =
        visibility_diagnostics(1.5F, 1.0F, unbalanced, 0.5F, 0.0F);
    assert(nearly(near_side.gradient_x, 0.001F));
    assert(!near_side.visible);
}

void straddling_neighbors_use_the_central_difference() {
    // Sign-opposed and balanced: strong evidence for a steep continuous plane,
    // so the gradient is trusted even though it exceeds the one-sided limit.
    constexpr DepthNeighbors steep{0.9F, 1.1F, 1.0F, 1.0F};
    assert(nearly(axis_gradient(1.0F, steep[0], steep[1], 1e-4F), 0.1F));
    // A missing neighbour falls back to the valid side when it looks
    // continuous.
    assert(
        nearly(axis_gradient(1.0F, kPaintClearDepth, 1.001F, 1e-4F), 0.001F));
    // ... and yields no gradient when that side is a discontinuity.
    assert(nearly(axis_gradient(1.0F, kPaintClearDepth, 9.0F, 1e-4F), 0.0F));
    // With both sides equally continuous the negative side wins the tie.
    assert(nearly(axis_gradient(1.0F, 0.999F, 1.001F, 1e-4F), 0.001F));
}

void vertical_axis_behaves_like_the_horizontal_one() {
    constexpr DepthNeighbors slope_y{1.0F, 1.0F, 0.98F, 1.02F};
    const auto diagnostics =
        visibility_diagnostics(1.01F, 1.0F, slope_y, 0.0F, 0.5F);
    assert(nearly(diagnostics.gradient_y, 0.02F));
    assert(diagnostics.visible);
}

void shader_source_matches_the_default_policy() {
    const auto glsl = visibility_glsl_source();
    assert(glsl.find("formwright_visible_surface") != std::string_view::npos);
    // The GLSL bakes the default policy in as literals; keep them in step.
    assert(kPolicy.symmetry_ratio == 4.0F &&
           glsl.find("small) * 4.0") != std::string_view::npos);
    assert(kPolicy.continuity_floor_scale == 32.0F &&
           glsl.find("base * 32.0") != std::string_view::npos);
    assert(kPolicy.continuity_relative == 2.0e-3F &&
           glsl.find("abs(center) * 2e-3") != std::string_view::npos);
    assert(kPolicy.footprint_padding == 0.25F &&
           glsl.find("base + 0.25 *") != std::string_view::npos);
    assert(glsl.find("1e29") != std::string_view::npos &&
           kPaintClearDepth == 1.0e29F);
}

} // namespace

int main() {
    invalid_depths_are_never_visible();
    flat_surface_accepts_itself_and_rejects_a_rear_shell();
    sloped_surface_predicts_depth_instead_of_widening_epsilon();
    one_sided_occlusion_jump_is_not_trusted_as_a_slope();
    straddling_neighbors_use_the_central_difference();
    vertical_axis_behaves_like_the_horizontal_one();
    shader_source_matches_the_default_policy();
    std::cout << "paint visibility policy ok\n";
    return 0;
}
